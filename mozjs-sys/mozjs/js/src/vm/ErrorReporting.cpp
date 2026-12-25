/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "vm/ErrorReporting.h"

#include "mozilla/PodOperations.h"
#include "mozilla/Span.h"
#include "mozilla/TextUtils.h"
#include "mozilla/Utf8.h"

#include <stdarg.h>
#include <string.h>
#include <utility>

#include "jsfriendapi.h"

#include "frontend/FrontendContext.h"  // AutoReportFrontendContext
#include "js/CharacterEncoding.h"      // JS::ConstUTF8CharsZ
#include "js/ColumnNumber.h"  // JS::ColumnNumberOneOrigin, JS::TaggedColumnNumberOneOrigin
#include "js/ErrorReport.h"           // JSErrorBase
#include "js/friend/ErrorMessages.h"  // js::GetErrorMessage, JSMSG_*
#include "js/Printf.h"                // JS_vsmprintf
#include "js/Utility.h"               // js_pod_malloc, JS::UniqueChars
#include "js/Warnings.h"              // JS::WarningReporter
#include "vm/ErrorObject.h"
#include "vm/FrameIter.h"
#include "vm/GlobalObject.h"
#include "vm/JSContext.h"

using namespace js;

using JS::HandleObject;
using JS::HandleValue;
using JS::UniqueTwoByteChars;

void js::CallWarningReporter(JSContext* cx, JSErrorReport* reportp) {
  MOZ_ASSERT(reportp->isWarning());

  if (JS::WarningReporter warningReporter = cx->runtime()->warningReporter) {
    warningReporter(cx, reportp);
  }
}

bool js::CompileError::throwError(JSContext* cx) {
  if (isWarning()) {
    CallWarningReporter(cx, this);
    return true;
  }

  // If there's a runtime exception type associated with this error
  // number, set that as the pending exception.  For errors occurring at
  // compile time, this is very likely to be a JSEXN_SYNTAXERR.
  return ErrorToException(cx, this, nullptr, nullptr);
}

bool js::ReportExceptionClosure::operator()(JSContext* cx) {
  cx->setPendingException(exn_, ShouldCaptureStack::Always);
  return false;
}

bool js::ReportCompileWarning(FrontendContext* fc, ErrorMetadata&& metadata,
                              UniquePtr<JSErrorNotes> notes,
                              unsigned errorNumber, va_list* args) {
  // On the main thread, report the error immediately. When compiling off
  // thread, save the error so that the thread finishing the parse can report
  // it later.
  CompileError err;

  err.notes = std::move(notes);
  err.isWarning_ = true;
  err.errorNumber = errorNumber;

  err.filename = JS::ConstUTF8CharsZ(metadata.filename);
  err.lineno = metadata.lineNumber;
  err.column = metadata.columnNumber;
  err.isMuted = metadata.isMuted;

  if (UniqueTwoByteChars lineOfContext = std::move(metadata.lineOfContext)) {
    err.initOwnedLinebuf(lineOfContext.release(), metadata.lineLength,
                         metadata.tokenOffset);
  }

  if (!ExpandErrorArgumentsVA(fc, GetErrorMessage, nullptr, errorNumber,
                              ArgumentsAreLatin1, &err, *args)) {
    return false;
  }

  return fc->reportWarning(std::move(err));
}

static void SelectNativeErrorFormat(JSContext* cx, JSErrorCallback* callback);
static const JSErrorFormatString* ChromiumProfileErrorMessage(void* userRef,
                                                              unsigned number);

// ---------------------------------------------------------------------------
// Chromium-compatible realm policy for parser diagnostics.
//
// V8 names the token it could not accept ("Unexpected identifier 'b'",
// "Unexpected end of input") where this parser names the construct it was
// expecting ("missing ) in parenthetical"). For the diagnostics listed in
// IsUnexpectedTokenDiagnostic the message is rebuilt from the source text at
// the error position, which is the token the parser stopped at.

static bool IsUnexpectedTokenDiagnostic(unsigned errorNumber) {
  switch (errorNumber) {
    case JSMSG_UNEXPECTED_TOKEN:
    case JSMSG_UNEXPECTED_TOKEN_NO_EXPECT:
    case JSMSG_PAREN_IN_PAREN:
    case JSMSG_BAD_PROP_ID:
    case JSMSG_NAME_AFTER_DOT:
    case JSMSG_CURLY_AFTER_BODY:
    case JSMSG_COLON_IN_COND:
    case JSMSG_UNNAMED_CLASS_STMT:
    case JSMSG_UNNAMED_FUNCTION_STMT:
    case JSMSG_CATCH_WITHOUT_TRY:
    case JSMSG_EXPORT_DECL_AT_TOP_LEVEL:
    case JSMSG_PAREN_AFTER_FOR:
    case JSMSG_PAREN_BEFORE_COND:
    case JSMSG_PAREN_BEFORE_WITH:
    case JSMSG_CURLY_BEFORE_TRY:
    case JSMSG_CURLY_BEFORE_CLASS:
    case JSMSG_PAREN_BEFORE_FORMAL:
    case JSMSG_BRACKET_AFTER_LIST:
    case JSMSG_CURLY_IN_COMPOUND:
    case JSMSG_NO_VARIABLE_NAME:
    case JSMSG_SEMI_AFTER_FOR_INIT:
    case JSMSG_COLON_AFTER_ID:
    case JSMSG_BAD_SWITCH:
    case JSMSG_MISSING_EXPR_AFTER_THROW:
    case JSMSG_DUPLICATE_LABEL:
    case JSMSG_EOF_BEFORE_END_OF_LITERAL:
    case JSMSG_GARBAGE_AFTER_INPUT:
    case JSMSG_YIELD_OUTSIDE_GENERATOR:
      return true;
    default:
      return false;
  }
}

static bool IsSourceIdentifierPart(char16_t ch) {
  return mozilla::IsAsciiAlphanumeric(ch) || ch == '$' || ch == '_' ||
         (ch >= 0x80 && ch != 0x2028 && ch != 0x2029 && ch != 0xA0 &&
          ch != 0xFEFF);
}

static bool IsSourceWhitespace(char16_t ch) {
  return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == 0x0B ||
         ch == 0x0C || ch == 0xA0 || ch == 0x2028 || ch == 0x2029 ||
         ch == 0xFEFF;
}

// Selects V8's diagnostic for the token starting at |offset| of |line|.
// |argument| receives the UTF-8 operand of one-argument messages. Returns
// JSMSG_NOT_AN_ERROR when the position does not hold a recognizable token.
static unsigned ChromiumUnexpectedTokenDiagnostic(unsigned errorNumber,
                                                  const char* firstArgument,
                                                  const char16_t* line,
                                                  size_t length, size_t offset,
                                                  JS::UniqueChars* argument) {
  if (errorNumber == JSMSG_EOF_BEFORE_END_OF_LITERAL) {
    // The argument is the pair of delimiters of the unterminated literal.
    return firstArgument && firstArgument[0] == '`'
               ? JSMSG_CHROMIUM_UNTERMINATED_TEMPLATE
               : JSMSG_CHROMIUM_INVALID_TOKEN;
  }
  if (errorNumber == JSMSG_UNEXPECTED_TOKEN && firstArgument &&
      strcmp(firstArgument, "'=>' after argument list") == 0) {
    // A parenthesized rest element that no arrow follows: V8 stops at the
    // rest punctuator.
    argument->reset(js_pod_malloc<char>(4));
    if (!*argument) {
      return JSMSG_NOT_AN_ERROR;
    }
    memcpy(argument->get(), "...", 4);
    return JSMSG_CHROMIUM_UNEXPECTED_TOKEN;
  }
  if (errorNumber == JSMSG_UNEXPECTED_TOKEN && firstArgument &&
      strncmp(firstArgument, "'=>' on the same line", 21) == 0) {
    // A line terminator before the arrow: V8 names the arrow.
    argument->reset(js_pod_malloc<char>(3));
    if (!*argument) {
      return JSMSG_NOT_AN_ERROR;
    }
    memcpy(argument->get(), "=>", 3);
    return JSMSG_CHROMIUM_UNEXPECTED_TOKEN;
  }
  if (!line) {
    return JSMSG_NOT_AN_ERROR;
  }
  while (offset < length && IsSourceWhitespace(line[offset])) {
    offset++;
  }
  // These are reported at a keyword V8 accepts; its complaint is about
  // what follows.
  auto skipKeyword = [&](const char* keyword) {
    size_t n = strlen(keyword);
    if (offset + n > length) {
      return;
    }
    for (size_t i = 0; i < n; i++) {
      if (line[offset + i] != char16_t(keyword[i])) {
        return;
      }
    }
    if (offset + n < length && IsSourceIdentifierPart(line[offset + n])) {
      return;
    }
    offset += n;
    while (offset < length && IsSourceWhitespace(line[offset])) {
      offset++;
    }
  };
  if (errorNumber == JSMSG_MISSING_EXPR_AFTER_THROW) {
    skipKeyword("throw");
  } else if (errorNumber == JSMSG_YIELD_OUTSIDE_GENERATOR) {
    skipKeyword("yield");
  }
  if (errorNumber == JSMSG_NAME_AFTER_DOT && offset >= 2 && offset < length &&
      line[offset] == '`' && line[offset - 1] == '.' &&
      line[offset - 2] == '?') {
    return JSMSG_CHROMIUM_OPTIONAL_TEMPLATE;
  }
  if (offset >= length) {
    return errorNumber == JSMSG_DUPLICATE_LABEL ? JSMSG_NOT_AN_ERROR
                                               : JSMSG_CHROMIUM_UNEXPECTED_EOS;
  }

  const char16_t ch = line[offset];
  if (errorNumber == JSMSG_UNEXPECTED_TOKEN && firstArgument && ch == ',' &&
      strcmp(firstArgument, "closing parenthesis") == 0) {
    // A comma after a parenthesized rest element.
    return JSMSG_CHROMIUM_REST_PARAMETER_LAST;
  }
  auto copy = [&](size_t count) {
    // Identifiers and punctuators are short; non-ASCII code units are
    // transcoded as UTF-8.
    mozilla::Span<const char16_t> units(line + offset, count);
    size_t capacity = count * 3 + 1;
    char* bytes = js_pod_malloc<char>(capacity);
    if (!bytes) {
      return false;
    }
    size_t written = mozilla::ConvertUtf16toUtf8(
        units, mozilla::Span<char>(bytes, capacity - 1));
    bytes[written] = 0;
    argument->reset(bytes);
    return true;
  };

  if (ch == '\\' && offset + 1 < length && line[offset + 1] == 'u') {
    // An identifier written with Unicode escapes is named decoded. Only
    // ASCII results are handled.
    char decoded[64];
    size_t out = 0;
    size_t i = offset;
    auto hex = [](char16_t c) -> int {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      if (c >= 'A' && c <= 'F') return c - 'A' + 10;
      return -1;
    };
    bool ok = true;
    while (i < length && out + 1 < sizeof(decoded)) {
      if (line[i] == '\\' && i + 1 < length && line[i + 1] == 'u') {
        i += 2;
        uint32_t code = 0;
        if (i < length && line[i] == '{') {
          i++;
          size_t digits = 0;
          while (i < length && hex(line[i]) >= 0 && digits < 6) {
            code = code * 16 + hex(line[i]);
            i++;
            digits++;
          }
          if (digits == 0 || i >= length || line[i] != '}') {
            ok = false;
            break;
          }
          i++;
        } else {
          if (i + 4 > length) {
            ok = false;
            break;
          }
          for (size_t d = 0; d < 4; d++) {
            int h = hex(line[i + d]);
            if (h < 0) {
              ok = false;
              break;
            }
            code = code * 16 + h;
          }
          if (!ok) {
            break;
          }
          i += 4;
        }
        if (code >= 0x80 || !(mozilla::IsAsciiAlphanumeric(char(code)) ||
                              code == '$' || code == '_')) {
          ok = false;
          break;
        }
        decoded[out++] = char(code);
      } else if (line[i] < 0x80 && IsSourceIdentifierPart(line[i])) {
        decoded[out++] = char(line[i]);
        i++;
      } else {
        break;
      }
    }
    if (ok && out > 0) {
      char* bytes = js_pod_malloc<char>(out + 1);
      if (!bytes) {
        return JSMSG_NOT_AN_ERROR;
      }
      memcpy(bytes, decoded, out);
      bytes[out] = 0;
      argument->reset(bytes);
      return JSMSG_CHROMIUM_UNEXPECTED_IDENTIFIER;
    }
  }
  if (mozilla::IsAsciiAlpha(ch) || ch == '$' || ch == '_' || ch >= 0x80) {
    size_t count = 1;
    while (offset + count < length &&
           IsSourceIdentifierPart(line[offset + count])) {
      count++;
    }
    if (!copy(count)) {
      return JSMSG_NOT_AN_ERROR;
    }
    if (errorNumber == JSMSG_DUPLICATE_LABEL) {
      return JSMSG_CHROMIUM_LABEL_REDECLARED;
    }
    static constexpr const char* tokens[] = {
        "break",    "case",   "catch",  "class",   "const",      "continue",
        "debugger", "default", "delete", "do",     "else",       "export",
        "extends",  "false",  "finally", "for",    "function",   "if",
        "import",   "in",     "instanceof", "new", "null",       "of",
        "return",   "super",  "switch", "this",    "throw",      "true",
        "try",      "typeof", "var",    "void",    "while",      "with",
    };
    if (strcmp(argument->get(), "enum") == 0) {
      return JSMSG_CHROMIUM_UNEXPECTED_RESERVED;
    }
    for (const char* token : tokens) {
      if (strcmp(argument->get(), token) == 0) {
        return JSMSG_CHROMIUM_UNEXPECTED_TOKEN;
      }
    }
    return JSMSG_CHROMIUM_UNEXPECTED_IDENTIFIER;
  }
  if (errorNumber == JSMSG_DUPLICATE_LABEL) {
    return JSMSG_NOT_AN_ERROR;
  }
  if (mozilla::IsAsciiDigit(ch) ||
      (ch == '.' && offset + 1 < length &&
       mozilla::IsAsciiDigit(line[offset + 1]))) {
    return JSMSG_CHROMIUM_UNEXPECTED_NUMBER;
  }
  if (ch == '"' || ch == '\'') {
    return JSMSG_CHROMIUM_UNEXPECTED_STRING;
  }
  if (ch == '`') {
    return JSMSG_CHROMIUM_UNEXPECTED_TEMPLATE;
  }
  if (errorNumber == JSMSG_UNNAMED_FUNCTION_STMT && ch == '(') {
    return JSMSG_CHROMIUM_FUNCTION_NAME_REQUIRED;
  }

  // Longest punctuator first.
  static constexpr const char* punctuators[] = {
      ">>>=", "...", "===", "!==", "**=", "<<=", ">>=", ">>>", "&&=", "||=",
      "??=",  "=>",  "==",  "!=",  "<=",  ">=",  "&&",  "||",  "??",  "?.",
      "++",   "--",  "+=",  "-=",  "*=",  "/=",  "%=",  "&=",  "|=",  "^=",
      "<<",   ">>",  "**",
  };
  size_t count = 1;
  for (const char* punctuator : punctuators) {
    size_t candidate = strlen(punctuator);
    if (offset + candidate > length) {
      continue;
    }
    bool matches = true;
    for (size_t i = 0; i < candidate; i++) {
      if (line[offset + i] != char16_t(punctuator[i])) {
        matches = false;
        break;
      }
    }
    if (matches) {
      count = candidate;
      break;
    }
  }
  if (ch < 0x21 || ch > 0x7E || !copy(count)) {
    return JSMSG_NOT_AN_ERROR;
  }
  return JSMSG_CHROMIUM_UNEXPECTED_TOKEN;
}

static bool ExpandChromiumCompileError(FrontendContext* fc,
                                       unsigned errorNumber,
                                       const char** messageArgs,
                                       js::CompileError* err, ...) {
  va_list unused;
  va_start(unused, err);
  bool expanded = js::ExpandErrorArgumentsVA(
      fc, GetErrorMessage, nullptr, errorNumber, messageArgs,
      js::ArgumentsAreUTF8, err, unused);
  va_end(unused);
  return expanded;
}

static void ReportCompileErrorImpl(FrontendContext* fc,
                                   js::ErrorMetadata&& metadata,
                                   js::UniquePtr<JSErrorNotes> notes,
                                   unsigned errorNumber, va_list* args,
                                   ErrorArgumentsType argumentsType) {
  js::CompileError err;

  err.notes = std::move(notes);
  err.isWarning_ = false;
  err.errorNumber = errorNumber;

  err.filename = JS::ConstUTF8CharsZ(metadata.filename);
  err.lineno = metadata.lineNumber;
  err.column = metadata.columnNumber;
  err.isMuted = metadata.isMuted;

  if (UniqueTwoByteChars lineOfContext = std::move(metadata.lineOfContext)) {
    err.initOwnedLinebuf(lineOfContext.release(), metadata.lineLength,
                         metadata.tokenOffset);
  }

  JSErrorCallback callback = GetErrorMessage;
  if (JSContext* cx = fc->maybeCurrentJSContext()) {
    SelectNativeErrorFormat(cx, &callback);
    if (callback == ChromiumProfileErrorMessage &&
        argumentsType != ArgumentsAreUnicode &&
        IsUnexpectedTokenDiagnostic(errorNumber)) {
      const char* firstArgument = nullptr;
      if (js_ErrorFormatString[errorNumber].argCount > 0) {
        va_list peek;
        va_copy(peek, *args);
        firstArgument = va_arg(peek, const char*);
        va_end(peek);
      }
      JS::UniqueChars argument;
      unsigned chromiumNumber = ChromiumUnexpectedTokenDiagnostic(
          errorNumber, firstArgument, err.linebuf(), err.linebufLength(),
          err.tokenOffset(), &argument);
      if (chromiumNumber != JSMSG_NOT_AN_ERROR) {
        err.errorNumber = chromiumNumber;
        const char* messageArgs[] = {argument.get(), nullptr};
        // A message without operands must not be handed an argument array.
        const bool takesArgument =
            js_ErrorFormatString[chromiumNumber].argCount > 0;
        if (takesArgument && !argument) {
          return;
        }
        if (!ExpandChromiumCompileError(
                fc, chromiumNumber, takesArgument ? messageArgs : nullptr,
                &err)) {
          return;
        }
        fc->reportError(std::move(err));
        return;
      }
    }
  }
  if (!js::ExpandErrorArgumentsVA(fc, callback, nullptr, errorNumber,
                                  argumentsType, &err, *args)) {
    return;
  }

  fc->reportError(std::move(err));
}

void js::ReportCompileErrorLatin1(FrontendContext* fc, ErrorMetadata&& metadata,
                                  UniquePtr<JSErrorNotes> notes,
                                  unsigned errorNumber, ...) {
  va_list args;
  va_start(args, errorNumber);
  ReportCompileErrorLatin1VA(fc, std::move(metadata), std::move(notes),
                             errorNumber, &args);
  va_end(args);
}

void js::ReportCompileErrorUTF8(FrontendContext* fc, ErrorMetadata&& metadata,
                                UniquePtr<JSErrorNotes> notes,
                                unsigned errorNumber, ...) {
  va_list args;
  va_start(args, errorNumber);
  ReportCompileErrorUTF8VA(fc, std::move(metadata), std::move(notes),
                           errorNumber, &args);
  va_end(args);
}

void js::ReportCompileErrorLatin1VA(FrontendContext* fc,
                                    ErrorMetadata&& metadata,
                                    UniquePtr<JSErrorNotes> notes,
                                    unsigned errorNumber, va_list* args) {
  ReportCompileErrorImpl(fc, std::move(metadata), std::move(notes), errorNumber,
                         args, ArgumentsAreLatin1);
}

void js::ReportCompileErrorUTF8VA(FrontendContext* fc, ErrorMetadata&& metadata,
                                  UniquePtr<JSErrorNotes> notes,
                                  unsigned errorNumber, va_list* args) {
  ReportCompileErrorImpl(fc, std::move(metadata), std::move(notes), errorNumber,
                         args, ArgumentsAreUTF8);
}

void js::ReportErrorToGlobal(JSContext* cx, Handle<GlobalObject*> global,
                             HandleValue error) {
  MOZ_ASSERT(!cx->isExceptionPending());
#ifdef DEBUG
  // No assertSameCompartment version that doesn't take JSContext...
  if (error.isObject()) {
    AssertSameCompartment(global, &error.toObject());
  }
#endif  // DEBUG
  js::ReportExceptionClosure report(error);
  PrepareScriptEnvironmentAndInvoke(cx, global, report);
}

static bool ReportError(JSContext* cx, JSErrorReport* reportp,
                        JSErrorCallback callback, void* userRef) {
  if (reportp->isWarning()) {
    CallWarningReporter(cx, reportp);
    return true;
  }

  // Check the error report, and set a JavaScript-catchable exception
  // if the error is defined to have an associated exception.
  return ErrorToException(cx, reportp, callback, userRef);
}

/*
 * The given JSErrorReport object have been zeroed and must not outlive
 * cx->fp() (otherwise owned fields may become invalid).
 */
static void PopulateReportBlame(JSContext* cx, JSErrorReport* report) {
  JS::Realm* realm = cx->realm();
  if (!realm) {
    return;
  }

  /*
   * Walk stack until we find a frame that is associated with a non-builtin
   * rather than a builtin frame and which we're allowed to know about.
   */
  NonBuiltinFrameIter iter(cx, realm->principals());
  if (iter.done()) {
    return;
  }

  report->filename = JS::ConstUTF8CharsZ(iter.filename());
  if (iter.hasScript()) {
    report->sourceId = iter.script()->scriptSource()->id();
  }
  JS::TaggedColumnNumberOneOrigin column;
  report->lineno = iter.computeLine(&column);
  report->column = JS::ColumnNumberOneOrigin(column.oneOriginValue());
  report->isMuted = iter.mutedErrors();
}

class MOZ_RAII AutoMessageArgs {
  size_t totalLength_;
  /* only {0} thru {9} supported */
  mozilla::Array<const char*, JS::MaxNumErrorArguments> args_;
  mozilla::Array<size_t, JS::MaxNumErrorArguments> lengths_;
  uint16_t count_;
  bool allocatedElements_ : 1;

 public:
  AutoMessageArgs() : totalLength_(0), count_(0), allocatedElements_(false) {
    PodArrayZero(args_);
  }

  ~AutoMessageArgs() {
    /* free the arguments only if we allocated them */
    if (allocatedElements_) {
      uint16_t i = 0;
      while (i < count_) {
        if (args_[i]) {
          js_free((void*)args_[i]);
        }
        i++;
      }
    }
  }

  const char* args(size_t i) const {
    MOZ_ASSERT(i < count_);
    return args_[i];
  }

  size_t totalLength() const { return totalLength_; }

  size_t lengths(size_t i) const {
    MOZ_ASSERT(i < count_);
    return lengths_[i];
  }

  uint16_t count() const { return count_; }

  /* Gather the arguments into an array, and accumulate their sizes.
   *
   * We could template on the type of argsArg, but we're already trusting people
   * to do the right thing with varargs, so might as well trust them on this
   * part too.  Upstream consumers do assert that it's the right thing.  Also,
   * if argsArg were strongly typed we'd still need casting below for this to
   * compile, because typeArg is not known at compile-time here.
   */
  template <typename Allocator>
  bool init(Allocator* alloc, void* argsArg, uint16_t countArg,
            ErrorArgumentsType typeArg, va_list ap) {
    MOZ_ASSERT(countArg > 0);

    count_ = countArg;

    for (uint16_t i = 0; i < count_; i++) {
      switch (typeArg) {
        case ArgumentsAreASCII:
        case ArgumentsAreUTF8: {
          const char* c = argsArg ? static_cast<const char**>(argsArg)[i]
                                  : va_arg(ap, const char*);
          args_[i] = c;
          MOZ_ASSERT_IF(typeArg == ArgumentsAreASCII,
                        JS::StringIsASCII(args_[i]));
          lengths_[i] = strlen(args_[i]);
          break;
        }
        case ArgumentsAreLatin1: {
          MOZ_ASSERT(!argsArg);
          const Latin1Char* latin1 = va_arg(ap, Latin1Char*);
          size_t len = strlen(reinterpret_cast<const char*>(latin1));
          mozilla::Range<const Latin1Char> range(latin1, len);
          char* utf8 = JS::CharsToNewUTF8CharsZ(alloc, range).c_str();
          if (!utf8) {
            return false;
          }

          args_[i] = utf8;
          lengths_[i] = strlen(utf8);
          allocatedElements_ = true;
          break;
        }
        case ArgumentsAreUnicode: {
          const char16_t* uc = argsArg
                                   ? static_cast<const char16_t**>(argsArg)[i]
                                   : va_arg(ap, const char16_t*);
          size_t len = js_strlen(uc);
          mozilla::Range<const char16_t> range(uc, len);
          char* utf8 = JS::CharsToNewUTF8CharsZ(alloc, range).c_str();
          if (!utf8) {
            return false;
          }

          args_[i] = utf8;
          lengths_[i] = strlen(utf8);
          allocatedElements_ = true;
          break;
        }
      }
      totalLength_ += lengths_[i];
    }
    return true;
  }
};

/*
 * The arguments from ap need to be packaged up into an array and stored
 * into the report struct.
 *
 * The format string addressed by the error number may contain operands
 * identified by the format {N}, where N is a decimal digit. Each of these
 * is to be replaced by the Nth argument from the va_list. The complete
 * message is placed into reportp->message_.
 *
 * Returns true if the expansion succeeds (can fail if out of memory).
 *
 * messageArgs is a `const char**` or a `const char16_t**` but templating on
 * that is not worth it here because AutoMessageArgs takes a void* anyway, and
 * using void* here simplifies our callers a bit.
 */
template <typename T>
static bool ExpandErrorArgumentsHelper(FrontendContext* fc,
                                       JSErrorCallback callback, void* userRef,
                                       const unsigned errorNumber,
                                       void* messageArgs,
                                       ErrorArgumentsType argumentsType,
                                       T* reportp, va_list ap) {
  const JSErrorFormatString* efs;

  if (!callback) {
    callback = GetErrorMessage;
  }

  efs = fc->gcSafeCallback(callback, userRef, errorNumber);

  if (efs) {
    if constexpr (std::is_same_v<T, JSErrorReport>) {
      reportp->exnType = efs->exnType;
    }

    MOZ_ASSERT(reportp->errorNumber == errorNumber);
    reportp->errorMessageName = efs->name;

    MOZ_ASSERT_IF(argumentsType == ArgumentsAreASCII,
                  JS::StringIsASCII(efs->format));

    uint16_t argCount = efs->argCount;
    MOZ_RELEASE_ASSERT(argCount <= JS::MaxNumErrorArguments);
    if (argCount > 0) {
      /*
       * Parse the error format, substituting the argument X
       * for {X} in the format.
       */
      if (efs->format) {
        const char* fmt;
        char* out;
        size_t expandedArgs = 0;
        size_t expandedLength;
        size_t len = strlen(efs->format);

        AutoMessageArgs args;
        if (!args.init(fc->getAllocator(), messageArgs, argCount, argumentsType,
                       ap)) {
          return false;
        }

        // A realm-specific format may use fewer arguments than its call
        // site passes (never one more than once), so size the buffer for
        // the format plus every argument.
        expandedLength = len + args.totalLength();
        char* utf8 = out =
            fc->getAllocator()->pod_malloc<char>(expandedLength + 1);
        if (!out) {
          return false;
        }

        fmt = efs->format;
        while (*fmt) {
          if (*fmt == '{') {
            if (mozilla::IsAsciiDigit(fmt[1])) {
              int d = AsciiDigitToNumber(fmt[1]);
              MOZ_RELEASE_ASSERT(d < args.count());
              strncpy(out, args.args(d), args.lengths(d));
              out += args.lengths(d);
              fmt += 3;
              expandedArgs++;
              continue;
            }
          }
          *out++ = *fmt++;
        }
        MOZ_RELEASE_ASSERT(expandedArgs <= args.count());
        *out = 0;

        reportp->initOwnedMessage(utf8);
      }
    } else {
      /* Non-null messageArgs should have at least one non-null arg. */
      MOZ_RELEASE_ASSERT(!messageArgs);
      /*
       * Zero arguments: the format string (if it exists) is the
       * entire message.
       */
      if (efs->format) {
        reportp->initBorrowedMessage(efs->format);
      }
    }
  }
  if (!reportp->message()) {
    /* where's the right place for this ??? */
    const char* defaultErrorMessage =
        "No error message available for error number %d";
    size_t nbytes = strlen(defaultErrorMessage) + 16;
    char* message = fc->getAllocator()->pod_malloc<char>(nbytes);
    if (!message) {
      return false;
    }
    snprintf(message, nbytes, defaultErrorMessage, errorNumber);
    reportp->initOwnedMessage(message);
  }
  return true;
}

bool js::ExpandErrorArgumentsVA(FrontendContext* fc, JSErrorCallback callback,
                                void* userRef, const unsigned errorNumber,
                                const char16_t** messageArgs,
                                ErrorArgumentsType argumentsType,
                                JSErrorReport* reportp, va_list ap) {
  MOZ_ASSERT(argumentsType == ArgumentsAreUnicode);
  return ExpandErrorArgumentsHelper(fc, callback, userRef, errorNumber,
                                    messageArgs, argumentsType, reportp, ap);
}

bool js::ExpandErrorArgumentsVA(FrontendContext* fc, JSErrorCallback callback,
                                void* userRef, const unsigned errorNumber,
                                const char** messageArgs,
                                ErrorArgumentsType argumentsType,
                                JSErrorReport* reportp, va_list ap) {
  MOZ_ASSERT(argumentsType != ArgumentsAreUnicode);
  return ExpandErrorArgumentsHelper(fc, callback, userRef, errorNumber,
                                    messageArgs, argumentsType, reportp, ap);
}

bool js::ExpandErrorArgumentsVA(FrontendContext* fc, JSErrorCallback callback,
                                void* userRef, const unsigned errorNumber,
                                ErrorArgumentsType argumentsType,
                                JSErrorReport* reportp, va_list ap) {
  return ExpandErrorArgumentsHelper(fc, callback, userRef, errorNumber, nullptr,
                                    argumentsType, reportp, ap);
}

bool js::ExpandErrorArgumentsVA(FrontendContext* fc, JSErrorCallback callback,
                                void* userRef, const unsigned errorNumber,
                                const char16_t** messageArgs,
                                ErrorArgumentsType argumentsType,
                                JSErrorNotes::Note* notep, va_list ap) {
  return ExpandErrorArgumentsHelper(fc, callback, userRef, errorNumber,
                                    messageArgs, argumentsType, notep, ap);
}

// Select native diagnostic formats at construction time for a realm's engine
// policy. Each entry below has an unambiguous semantic meaning at all of its
// call sites. Context-dependent diagnostics (number methods, typed arrays,
// BigInt binary operations, property receivers, etc.) keep dedicated call-site
// handling so actual values and operation names cannot be lost here.
static const JSErrorFormatString* ChromiumNativeErrorMessage(void* userRef,
                                                             unsigned number) {
  switch (number) {
    case JSMSG_BAD_URI: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_URI", "URI malformed", 0, JSEXN_URIERR};
      return &format;
    }
    case JSMSG_INVALID_DATE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_INVALID_DATE", "Invalid time value", 0, JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_INVALID_NORMALIZE_FORM: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_INVALID_NORMALIZE_FORM",
          "The normalization form should be one of NFC, NFD, NFKC, NFKD.", 0,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_EMPTY_ARRAY_REDUCE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_EMPTY_ARRAY_REDUCE",
          "Reduce of empty array with no initial value", 0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_SYMBOL_TO_STRING: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_SYMBOL_TO_STRING", "Cannot convert a Symbol value to a string",
          0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_NONINTEGER_NUMBER_TO_BIGINT: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_NONINTEGER_NUMBER_TO_BIGINT",
          "The number {0} cannot be converted to a BigInt because it is not an "
          "integer",
          1, JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_BAD_WEAKMAP_KEY:
    case JSMSG_WEAKMAP_KEY_CANT_BE_HELD_WEAKLY:
    case JSMSG_WEAKMAP_KEY_MUST_BE_AN_OBJECT: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_WEAKMAP_KEY", "Invalid value used as weak map key", 0,
          JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_RESULTING_STRING_TOO_LARGE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_RESULTING_STRING_TOO_LARGE", "Invalid string length", 0,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_BAD_INSTANCEOF_RHS: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_INSTANCEOF_RHS",
          "Right-hand side of 'instanceof' is not an object", 0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_OVER_RECURSED: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_OVER_RECURSED", "Maximum call stack size exceeded", 0,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_IDSTART_AFTER_NUMBER: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_IDSTART_AFTER_NUMBER", "Invalid or unexpected token", 0,
          JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_BAD_CONST_ASSIGN: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_CONST_ASSIGN", "Assignment to constant variable.", 0,
          JSEXN_TYPEERR};
      return &format;
    }
    default:
      return GetErrorMessage(userRef, number);
  }
}

// The remaining diagnostics of a realm that presents itself as Chromium.
static const JSErrorFormatString* ChromiumProfileErrorMessage(void* userRef,
                                                              unsigned number) {
  switch (number) {
    // Same call-site arguments as the engine's own message, V8's wording.
    // A format may leave an argument unused.
    case JSMSG_DUPLICATE_VARIANT_SUBTAG: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_DUPLICATE_VARIANT_SUBTAG",
          "Incorrect locale information provided", 0, JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_INVALID_DATETIME_OPTION: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_INVALID_DATETIME_OPTION", "Invalid option : option", 2,
          JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_UNINITIALIZED_LEXICAL: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_UNINITIALIZED_LEXICAL",
          "Cannot access '{0}' before initialization",
          1, JSEXN_REFERENCEERR};
      return &format;
    }
    case JSMSG_UNINITIALIZED_THIS: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_UNINITIALIZED_THIS",
          "Must call super constructor in derived class before accessing 'this' or returning from derived constructor",
          0, JSEXN_REFERENCEERR};
      return &format;
    }
    case JSMSG_UNDEFINED_CURRENCY: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_UNDEFINED_CURRENCY",
          "Currency code is required with currency style.",
          0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_INVALID_CURRENCY_CODE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_INVALID_CURRENCY_CODE",
          "Invalid currency code : {0}",
          1, JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_INVALID_UNIT_IDENTIFIER: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_INVALID_UNIT_IDENTIFIER",
          "Invalid unit argument for Intl.NumberFormat() '{0}'",
          1, JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_UNDEFINED_UNIT: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_UNDEFINED_UNIT",
          "Invalid unit argument for Intl.NumberFormat() ''",
          0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_TIMEZONE_INVALID_IDENTIFIER: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_TIMEZONE_INVALID_IDENTIFIER",
          "Invalid time zone specified: {0}",
          1, JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_CANT_SET_PROTO_CYCLE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_CANT_SET_PROTO_CYCLE",
          "Cyclic __proto__ value",
          0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_OFFSET_OUT_OF_DATAVIEW: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_OFFSET_OUT_OF_DATAVIEW",
          "Offset is outside the bounds of the DataView",
          0, JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_ARRAYBUFFER_LENGTH_LARGER_THAN_MAXIMUM: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_ARRAYBUFFER_LENGTH_LARGER_THAN_MAXIMUM",
          "Invalid array buffer max length",
          0, JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_OBJECT_REQUIRED_PROP_DESC: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_OBJECT_REQUIRED_PROP_DESC",
          "Property description must be an object: {0}",
          1, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_TYPED_ARRAY_CONSTRUCT_OFFSET_MISALIGNED: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TYPED_ARRAY_CONSTRUCT_OFFSET_MISALIGNED",
          "byte length of {0}Array should be a multiple of {1}",
          2, JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_ILLEGAL_CHARACTER: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_ILLEGAL_CHARACTER",
          "Invalid or unexpected token",
          1, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_MISSING_PRIVATE_NAME: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_MISSING_PRIVATE_NAME",
          "Invalid or unexpected token",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_MISSING_HEXDIGITS: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_MISSING_HEXDIGITS",
          "Invalid or unexpected token",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_MISSING_BINARY_DIGITS: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_MISSING_BINARY_DIGITS",
          "Invalid or unexpected token",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_MISSING_OCTAL_DIGITS: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_MISSING_OCTAL_DIGITS",
          "Invalid or unexpected token",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_MISSING_EXPONENT: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_MISSING_EXPONENT",
          "Invalid or unexpected token",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_BAD_ESCAPE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_ESCAPE",
          "Invalid or unexpected token",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_UNICODE_OVERFLOW: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_UNICODE_OVERFLOW",
          "Undefined Unicode code-point",
          1, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_MALFORMED_ESCAPE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_MALFORMED_ESCAPE",
          "Invalid {0} escape sequence",
          1, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_STRICT_CODE_WITH: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_STRICT_CODE_WITH",
          "Strict mode code may not include a with statement",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_BAD_DESTRUCT_TARGET: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_DESTRUCT_TARGET",
          "Invalid destructuring assignment target",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_UNTERMINATED_REGEXP: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_UNTERMINATED_REGEXP",
          "Invalid regular expression: missing /",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_BAD_REGEXP_FLAG: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_REGEXP_FLAG",
          "Invalid regular expression flags",
          1, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_BAD_LEFTSIDE_OF_ASS: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_LEFTSIDE_OF_ASS",
          "Invalid left-hand side in assignment",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_TOUGH_BREAK: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TOUGH_BREAK",
          "Illegal break statement",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_BAD_CONTINUE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_CONTINUE",
          "Illegal continue statement: no surrounding iteration statement",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_DUPLICATE_CONSTRUCTOR: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_DUPLICATE_CONSTRUCTOR",
          "A class may only have one constructor",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_BAD_CONST_DECL: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_CONST_DECL",
          "Missing initializer in const declaration",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_BAD_DESTRUCT_DECL: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_DESTRUCT_DECL",
          "Missing initializer in destructuring declaration",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_DUPLICATE_FORMAL: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_DUPLICATE_FORMAL",
          "Duplicate parameter name not allowed in this context",
          1, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_IMPORT_DECL_AT_TOP_LEVEL: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_IMPORT_DECL_AT_TOP_LEVEL",
          "Cannot use import statement outside a module",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_IMPORT_META_OUTSIDE_MODULE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_IMPORT_META_OUTSIDE_MODULE",
          "Cannot use 'import.meta' outside a module",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_LEXICAL_DECL_DEFINES_LET: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_LEXICAL_DECL_DEFINES_LET",
          "let is disallowed as a lexically bound name",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_MISMATCHED_PLACEMENT: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_MISMATCHED_PLACEMENT",
          "Identifier '{1}' has already been declared",
          2, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_BAD_OPTIONAL_TEMPLATE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_OPTIONAL_TEMPLATE",
          "Invalid tagged template on optional chain",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_PARAMETER_AFTER_REST: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_PARAMETER_AFTER_REST",
          "Rest parameter must be last formal parameter",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_REDECLARED_VAR: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_REDECLARED_VAR",
          "Identifier '{1}' has already been declared",
          2, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_BAD_NEW_OPTIONAL: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_NEW_OPTIONAL",
          "Invalid optional chain from new expression",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_BAD_NEWTARGET: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_NEWTARGET",
          "new.target expression is not allowed here",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_BAD_RETURN_OR_YIELD: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_RETURN_OR_YIELD",
          "Illegal return statement",
          1, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_BAD_SUPER: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_SUPER",
          "'super' keyword unexpected here",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_CATCH_OR_FINALLY: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_CATCH_OR_FINALLY",
          "Missing catch or finally after try",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_NUMBER_END_WITH_UNDERSCORE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_NUMBER_END_WITH_UNDERSCORE",
          "Numeric separators are not allowed at the end of numeric literals",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_NUMBER_MULTIPLE_ADJACENT_UNDERSCORES: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_NUMBER_MULTIPLE_ADJACENT_UNDERSCORES",
          "Only one underscore is allowed as numeric separator",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_TEMPLSTR_UNTERM_EXPR: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPLSTR_UNTERM_EXPR",
          "Missing } in template expression",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_MISSING_PRIVATE_DECL: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_MISSING_PRIVATE_DECL",
          "Private field '{0}' must be declared in an enclosing class",
          1, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_AWAIT_OUTSIDE_ASYNC_OR_MODULE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_AWAIT_OUTSIDE_ASYNC_OR_MODULE",
          "await is only valid in async functions and the top level bodies of modules",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_RESERVED_ID: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_RESERVED_ID",
          "Unexpected strict mode reserved word",
          1, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_BAD_STRICT_ASSIGN: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_STRICT_ASSIGN",
          "Unexpected eval or arguments in strict mode",
          1, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_DEPRECATED_DELETE_OPERAND: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_DEPRECATED_DELETE_OPERAND",
          "Delete of an unqualified identifier in strict mode.",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_DEPRECATED_OCTAL_LITERAL: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_DEPRECATED_OCTAL_LITERAL",
          "Octal literals are not allowed in strict mode.",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_BAD_POW_LEFTSIDE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_POW_LEFTSIDE",
          "Unary operator used immediately before exponentiation expression. Parenthesis must be used to disambiguate operator precedence",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    default:
      return ChromiumNativeErrorMessage(userRef, number);
  }
}

static void SelectNativeErrorFormat(JSContext* cx, JSErrorCallback* callback) {
  if (*callback != GetErrorMessage || !cx->realm()) {
    return;
  }
  const auto& options = cx->realm()->creationOptions();
  if (options.chromiumProfile()) {
    *callback = ChromiumProfileErrorMessage;
  } else if (options.compactNativeFunctionSource()) {
    *callback = ChromiumNativeErrorMessage;
  }
}

bool js::ReportErrorNumberVA(JSContext* cx, IsWarning isWarning,
                             JSErrorCallback callback, void* userRef,
                             const unsigned errorNumber,
                             ErrorArgumentsType argumentsType, va_list ap) {
  SelectNativeErrorFormat(cx, &callback);
  JSErrorReport report;
  report.isWarning_ = isWarning == IsWarning::Yes;
  report.errorNumber = errorNumber;
  PopulateReportBlame(cx, &report);

  AutoReportFrontendContext fc(cx);
  if (!ExpandErrorArgumentsVA(&fc, callback, userRef, errorNumber,
                              argumentsType, &report, ap)) {
    return false;
  }

  if (!ReportError(cx, &report, callback, userRef)) {
    return false;
  }

  return report.isWarning();
}

template <typename CharT>
static bool ExpandErrorArguments(FrontendContext* fc, JSErrorCallback callback,
                                 void* userRef, const unsigned errorNumber,
                                 const CharT** messageArgs,
                                 js::ErrorArgumentsType argumentsType,
                                 JSErrorReport* reportp, ...) {
  va_list ap;
  va_start(ap, reportp);
  bool expanded =
      js::ExpandErrorArgumentsVA(fc, callback, userRef, errorNumber,
                                 messageArgs, argumentsType, reportp, ap);
  va_end(ap);
  return expanded;
}

template <js::ErrorArgumentsType argType, typename CharT>
static bool ReportErrorNumberArray(JSContext* cx, IsWarning isWarning,
                                   JSErrorCallback callback, void* userRef,
                                   const unsigned errorNumber,
                                   const CharT** args) {
  static_assert(
      (argType == ArgumentsAreUnicode && std::is_same_v<CharT, char16_t>) ||
          (argType != ArgumentsAreUnicode && std::is_same_v<CharT, char>),
      "Mismatch between character type and argument type");

  SelectNativeErrorFormat(cx, &callback);
  JSErrorReport report;
  report.isWarning_ = isWarning == IsWarning::Yes;
  report.errorNumber = errorNumber;
  PopulateReportBlame(cx, &report);

  AutoReportFrontendContext fc(cx);
  if (!ExpandErrorArguments(&fc, callback, userRef, errorNumber, args, argType,
                            &report)) {
    return false;
  }

  if (!ReportError(cx, &report, callback, userRef)) {
    return false;
  }

  return report.isWarning();
}

bool js::ReportErrorNumberUCArray(JSContext* cx, IsWarning isWarning,
                                  JSErrorCallback callback, void* userRef,
                                  const unsigned errorNumber,
                                  const char16_t** args) {
  return ReportErrorNumberArray<ArgumentsAreUnicode>(
      cx, isWarning, callback, userRef, errorNumber, args);
}

bool js::ReportErrorNumberUTF8Array(JSContext* cx, IsWarning isWarning,
                                    JSErrorCallback callback, void* userRef,
                                    const unsigned errorNumber,
                                    const char** args) {
  return ReportErrorNumberArray<ArgumentsAreUTF8>(cx, isWarning, callback,
                                                  userRef, errorNumber, args);
}

bool js::ReportErrorVA(JSContext* cx, IsWarning isWarning, const char* format,
                       js::ErrorArgumentsType argumentsType, va_list ap) {
  JSErrorReport report;

  UniqueChars message(JS_vsmprintf(format, ap));
  if (!message) {
    ReportOutOfMemory(cx);
    return false;
  }

  MOZ_ASSERT_IF(argumentsType == ArgumentsAreASCII,
                JS::StringIsASCII(message.get()));

  report.isWarning_ = isWarning == IsWarning::Yes;
  report.errorNumber = JSMSG_USER_DEFINED_ERROR;
  if (argumentsType == ArgumentsAreASCII || argumentsType == ArgumentsAreUTF8) {
    report.initOwnedMessage(message.release());
  } else {
    MOZ_ASSERT(argumentsType == ArgumentsAreLatin1);
    JS::Latin1Chars latin1(message.get(), strlen(message.get()));
    JS::UTF8CharsZ utf8(JS::CharsToNewUTF8CharsZ(cx, latin1));
    if (!utf8) {
      return false;
    }
    report.initOwnedMessage(reinterpret_cast<const char*>(utf8.get()));
  }
  PopulateReportBlame(cx, &report);

  if (!ReportError(cx, &report, nullptr, nullptr)) {
    return false;
  }

  return report.isWarning();
}

void js::MaybePrintAndClearPendingException(JSContext* cx) {
  if (!cx->isExceptionPending()) {
    return;
  }

  AutoClearPendingException acpe(cx);

  JS::ExceptionStack exnStack(cx);
  if (!JS::StealPendingExceptionStack(cx, &exnStack)) {
    fprintf(stderr, "error getting pending exception\n");
    return;
  }

  JS::ErrorReportBuilder report(cx);
  if (!report.init(cx, exnStack, JS::ErrorReportBuilder::WithSideEffects)) {
    fprintf(stderr, "out of memory initializing JS::ErrorReportBuilder\n");
    return;
  }

  MOZ_ASSERT(!report.report()->isWarning());
  JS::PrintError(stderr, report, true);
}
