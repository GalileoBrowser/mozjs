/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "vm/ErrorReporting.h"

#include "mozilla/PodOperations.h"
#include "mozilla/Span.h"
#include "mozilla/TextUtils.h"
#include "mozilla/Utf8.h"

#include <stdarg.h>
#include <algorithm>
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
#include "js/Vector.h"
#include "js/Warnings.h"              // JS::WarningReporter
#include "vm/ErrorObject.h"
#include "vm/FrameIter.h"
#include "vm/JSFunction.h"  // js::FunctionConstructorFinalBrace
#include "vm/GlobalObject.h"
#include "vm/JSContext.h"
#include "frontend/ChromiumSyntaxError.h"
#include "util/Unicode.h"
#include "vm/ChromiumReport.h"
#include "vm/ChromiumErrors.h"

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
  if (!ErrorToException(cx, this, nullptr, nullptr)) {
    return false;
  }
  if (isChromium && UsesChromiumErrors(cx)) {
    SetPendingErrorLocation(cx, chromiumName.get(), lineno,
                            column.oneOriginValue());
  }
  return true;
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
// Syntax errors as V8 reports them. What its parser says about a program can't
// be told from this engine's error: it goes on after an error, and it finds
// some errors in another order. So the program is parsed again.

static thread_local AutoCompilingDynamicCode::Kind sDynamicCodeKind =
    AutoCompilingDynamicCode::Kind::None;
static thread_local uint32_t sDynamicCodeParametersEnd = 0;

js::AutoCompilingDynamicCode::AutoCompilingDynamicCode(Kind kind,
                                                       uint32_t parametersEnd)
    : previousKind_(sDynamicCodeKind),
      previousParametersEnd_(sDynamicCodeParametersEnd) {
  sDynamicCodeKind = kind;
  sDynamicCodeParametersEnd = parametersEnd;
}

js::AutoCompilingDynamicCode::~AutoCompilingDynamicCode() {
  sDynamicCodeKind = previousKind_;
  sDynamicCodeParametersEnd = previousParametersEnd_;
}

AutoCompilingDynamicCode::Kind js::AutoCompilingDynamicCode::currentKind() {
  return sDynamicCodeKind;
}

uint32_t js::AutoCompilingDynamicCode::currentParametersEnd() {
  return sDynamicCodeParametersEnd;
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

// V8's error for the program that |metadata| is about. Sets the position of
// |err| as well.
static bool FindChromiumCompileError(FrontendContext* fc,
                                     const js::ErrorMetadata& metadata,
                                     js::CompileError* err,
                                     JS::UniqueChars* message) {
  Vector<char16_t, 0, SystemAllocPolicy> buffer;
  mozilla::Span<const char16_t> source = metadata.program;

  using DynamicCode = js::AutoCompilingDynamicCode;
  const DynamicCode::Kind dynamicKind = DynamicCode::currentKind();
  const bool isFunction = dynamicKind == DynamicCode::Kind::Function;
  if (isFunction || !metadata.utf8Program.empty()) {
    // V8 has the text of a dynamic function in parentheses.
    const size_t capacity =
        metadata.utf8Program.size() + metadata.program.size() + 2;
    if (!buffer.growByUninitialized(capacity)) {
      return false;
    }
    size_t length = 0;
    if (isFunction) {
      buffer[length++] = '(';
    }
    if (!metadata.utf8Program.empty()) {
      length += mozilla::ConvertUtf8toUtf16(
          mozilla::Span(
              reinterpret_cast<const char*>(metadata.utf8Program.data()),
              metadata.utf8Program.size()),
          mozilla::Span(buffer.begin() + length, buffer.end()));
    } else {
      std::copy_n(source.data(), source.size(), buffer.begin() + length);
      length += source.size();
    }
    if (isFunction) {
      buffer[length++] = ')';
    }
    source = mozilla::Span<const char16_t>(buffer.begin(), length);
  }
  if (source.empty()) {
    return false;
  }
  if (dynamicKind == DynamicCode::Kind::FunctionBody) {
    // The end of the function isn't part of the body.
    constexpr size_t endLength = FunctionConstructorFinalBrace.length();
    if (source.size() < endLength) {
      return false;
    }
    source = source.First(source.size() - endLength);
  }

  using Program = js::frontend::ChromiumProgram;
  Program program;
  program.isStrict = metadata.isStrictProgram;
  switch (dynamicKind) {
    case DynamicCode::Kind::None:
      program.kind = metadata.isModuleProgram ? Program::Kind::Module
                                              : Program::Kind::Script;
      break;
    case DynamicCode::Kind::Eval:
      program.kind = Program::Kind::Eval;
      break;
    case DynamicCode::Kind::FunctionEval:
      program.kind = Program::Kind::FunctionEval;
      break;
    case DynamicCode::Kind::Function:
      program.kind = Program::Kind::DynamicFunction;
      program.parametersEnd = DynamicCode::currentParametersEnd() + 1;
      break;
    case DynamicCode::Kind::FunctionBody:
      program.kind = Program::Kind::FunctionBody;
      break;
  }

  js::frontend::ChromiumSyntaxError error;
  if (!js::frontend::FindChromiumSyntaxError(fc, source, program, &error)) {
    return false;
  }
  *message = std::move(error.message);
  if (error.sourceURL) {
    err->chromiumName = std::move(error.sourceURL);
  } else if (!metadata.isUnnamed && metadata.filename.c_str()) {
    err->chromiumName = DuplicateString(metadata.filename.c_str());
  }

  uint32_t line = metadata.programLine;
  uint32_t column = metadata.programColumn;
  bool isAtHead = metadata.startsAtFunctionBody;
  for (size_t i = 0; i < error.begin && i < source.size(); i++) {
    const char16_t ch = source[i];
    const bool endsLine =
        ch == '\n' || ch == unicode::LINE_SEPARATOR ||
        ch == unicode::PARA_SEPARATOR ||
        (ch == '\r' && !(i + 1 < source.size() && source[i + 1] == '\n'));
    line += endsLine;
    if (isAtHead) {
      isAtHead = !endsLine;
      continue;
    }
    column = endsLine ? 1 : column + 1;
  }
  err->lineno = line;
  err->column = JS::ColumnNumberOneOrigin(column);
  return true;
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
  err.isChromium = metadata.isChromium;

  if (UniqueTwoByteChars lineOfContext = std::move(metadata.lineOfContext)) {
    err.initOwnedLinebuf(lineOfContext.release(), metadata.lineLength,
                         metadata.tokenOffset);
  }

  JSErrorCallback callback = GetErrorMessage;
  if (JSContext* cx = fc->maybeCurrentJSContext()) {
    SelectNativeErrorFormat(cx, &callback);
  } else if (metadata.isChromium) {
    callback = ChromiumProfileErrorMessage;
  }
  if (callback == ChromiumProfileErrorMessage &&
      js_ErrorFormatString[errorNumber].exnType == JSEXN_SYNTAXERR &&
      errorNumber != JSMSG_CHROMIUM_REGEXP_SYNTAX) {
    JS::UniqueChars message;
    if (FindChromiumCompileError(fc, metadata, &err, &message)) {
      err.errorNumber = JSMSG_CHROMIUM_SYNTAX_ERROR;
      const char* messageArgs[] = {message.get(), nullptr};
      if (ExpandChromiumCompileError(fc, JSMSG_CHROMIUM_SYNTAX_ERROR,
                                     messageArgs, &err)) {
        fc->reportError(std::move(err));
      }
      return;
    }
  }
  if (!js::ExpandErrorArgumentsVA(fc, callback, nullptr, errorNumber,
                                  argumentsType, &err, *args)) {
    return;
  }

  // Not an error of a text without a name, such as an argument of RegExp().
  err.isChromium = metadata.isChromium && metadata.filename.c_str();
  if (err.isChromium && !metadata.isUnnamed) {
    err.chromiumName = DuplicateString(metadata.filename.c_str());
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
    case JSMSG_TEMPORAL_DURATION_INVALID_SIGN: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_DURATION_INVALID_SIGN",
          "Temporal error: Duration was not valid.", 2,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_DURATION_INVALID_NON_FINITE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_DURATION_INVALID_NON_FINITE",
          "Temporal error: Duration was not valid.", 2,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_DURATION_INVALID_NORMALIZED_TIME: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_DURATION_INVALID_NORMALIZED_TIME",
          "Temporal error: Duration was not valid.", 0,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_DURATION_MISSING_UNIT: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_DURATION_MISSING_UNIT",
          "Temporal error: Did not provide any valid Duration fields.", 0,
          JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_INSTANT_NONINTEGER: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_INSTANT_NONINTEGER",
          "Temporal error: Expected finite integer.", 1,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_TIMEZONE_INSTANT_AMBIGUOUS: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_TIMEZONE_INSTANT_AMBIGUOUS",
          "Temporal error: Rejecting ambiguous time zones.", 0,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_TIMEZONE_INSTANT_AMBIGUOUS_DATE_SKIPPED: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_TIMEZONE_INSTANT_AMBIGUOUS_DATE_SKIPPED",
          "Temporal error: Rejecting ambiguous time zones.", 0,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_ZONED_DATE_TIME_NO_TIME_FOUND: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_ZONED_DATE_TIME_NO_TIME_FOUND",
          "Temporal error: Offsets could not be determined without disambiguation", 0,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_TIMEZONE_INCOMPATIBLE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_TIMEZONE_INCOMPATIBLE",
          "Temporal error: Timezones must be the same if unit is a day unit.", 2,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_DURATION_NOT_INTEGER: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_DURATION_NOT_INTEGER",
          "Temporal error: Expected finite integer.", 2,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_DURATION_MISSING_UNIT_SPECIFIER: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_DURATION_MISSING_UNIT_SPECIFIER",
          "Temporal error: smallestUnit and largestUnit cannot both be None.", 0,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_INVALID_INTEGER: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_INVALID_INTEGER",
          "Temporal error: Expected finite integer.", 1,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_INVALID_UNIT_RANGE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_INVALID_UNIT_RANGE",
          "Temporal error: smallestUnit was larger than largestunit in DifferenceeSettings", 0,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_INVALID_NUMBER: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_INVALID_NUMBER",
          "Temporal error: Expected positive integer.", 1,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_CALENDAR_INVALID_ERA: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_CALENDAR_INVALID_ERA",
          "Temporal error: Unknown era.", 1,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_CALENDAR_INCOMPATIBLE_MONTHCODE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_CALENDAR_INCOMPATIBLE_MONTHCODE",
          "Temporal error: Month does not match monthCode.", 2,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_CALENDAR_INCOMPATIBLE_YEAR: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_CALENDAR_INCOMPATIBLE_YEAR",
          "Temporal error: Inconsistent year.", 2,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_CALENDAR_INVALID_MONTHCODE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_CALENDAR_INVALID_MONTHCODE",
          "Temporal error: MonthCode was not valid for the current calendar.", 1,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_PLAIN_TIME_MISSING_UNIT: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_PLAIN_TIME_MISSING_UNIT",
          "Temporal error: Must specify at least one time field.", 0,
          JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_MISSING_TEMPORAL_FIELDS: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_MISSING_TEMPORAL_FIELDS",
          "Temporal error: Must specify at least one calendar field.", 0,
          JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_UNEXPECTED_PROPERTY: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_UNEXPECTED_PROPERTY",
          "Temporal error: Argument to with() must contain some date/time fields.", 1,
          JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_MISSING_PROPERTY: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_MISSING_PROPERTY",
          "Temporal error: Must specify time zone.", 1,
          JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_PLAIN_DATE_INVALID: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_PLAIN_DATE_INVALID",
          "Temporal error: Date is not within ISO date time limits.", 0,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_PLAIN_DATE_TIME_INVALID: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_PLAIN_DATE_TIME_INVALID",
          "Temporal error: IsoDateTime not within a valid range.", 0,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_PLAIN_YEAR_MONTH_INVALID: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_PLAIN_YEAR_MONTH_INVALID",
          "Temporal error: Exceeded valid range.", 0,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_PLAIN_MONTH_DAY_INVALID: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_PLAIN_MONTH_DAY_INVALID",
          "Temporal error: Date is not within ISO date time limits.", 0,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_INSTANT_INVALID: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_INSTANT_INVALID",
          "Temporal error: Instant nanoseconds are not within a valid epoch range.", 0,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_INSTANT_BAD_DURATION: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_INSTANT_BAD_DURATION",
          "Temporal error: Largest unit cannot be a date unit", 1,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_PLAIN_YEAR_MONTH_BAD_DURATION: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_PLAIN_YEAR_MONTH_BAD_DURATION",
          "Temporal error: Can only add years or months to PlainYearMonth.", 1,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TEMPORAL_CALENDAR_INCOMPATIBLE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TEMPORAL_CALENDAR_INCOMPATIBLE", "Mismatched calendars.", 2,
          JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_INVALID_LOCALES_ELEMENT: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_INVALID_LOCALES_ELEMENT",
          "Language ID should be string or object.", 0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_UNDEFINED_TYPE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_UNDEFINED_TYPE",
          "invalid_argument", 0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_UNDEFINED_DATE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_UNDEFINED_DATE",
          "Invalid time value", 2, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_DATE_NOT_FINITE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_DATE_NOT_FINITE",
          "Invalid time value", 2, JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_INVALID_DATETIME_STYLE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_INVALID_DATETIME_STYLE",
          "Invalid option : {0}", 2, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_INVALID_FORMAT_OPTIONS: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_INVALID_FORMAT_OPTIONS",
          "Invalid argument for Temporal [object {0}]", 1, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_CANT_REDEFINE_ARRAY_LENGTH: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_CANT_REDEFINE_ARRAY_LENGTH",
          "Cannot redefine property: length", 0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_ALLOC_OVERFLOW: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_ALLOC_OVERFLOW",
          "Invalid string length", 0, JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_TOO_LONG_ARRAY: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TOO_LONG_ARRAY",
          "Invalid array length", 0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_TYPED_ARRAY_BAD_HEX_DIGIT: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TYPED_ARRAY_BAD_HEX_DIGIT",
          "Input string must contain hex characters in even length", 1, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_SHORT_ARRAY_BUFFER_RETURNED: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_SHORT_ARRAY_BUFFER_RETURNED",
          "Derived ArrayBuffer constructor created a buffer which was too small", 2, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_SHORT_TYPED_ARRAY_RETURNED: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_SHORT_TYPED_ARRAY_RETURNED",
          "Derived TypedArray constructor created an array which was too small", 2, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_TYPED_ARRAY_NOT_COMPATIBLE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TYPED_ARRAY_NOT_COMPATIBLE",
          "Cannot mix BigInt and other types, use explicit conversions", 2, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_PROPERTY_NOT_CALLABLE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_PROPERTY_NOT_CALLABLE",
          "string \"{0}\" is not a function", 1, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_PROMISE_RESOLVE_FUNCTION_NOT_CALLABLE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_PROMISE_RESOLVE_FUNCTION_NOT_CALLABLE",
          "Promise resolve or reject function is not callable", 0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_PROMISE_REJECT_FUNCTION_NOT_CALLABLE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_PROMISE_REJECT_FUNCTION_NOT_CALLABLE",
          "Promise resolve or reject function is not callable", 0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_PROMISE_CAPABILITY_HAS_SOMETHING_ALREADY: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_PROMISE_CAPABILITY_HAS_SOMETHING_ALREADY",
          "Promise executor has already been invoked with non-undefined arguments", 0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_EXEC_NOT_OBJORNULL: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_EXEC_NOT_OBJORNULL",
          "RegExp exec method returned something other than an Object or null", 0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_ATOMICS_PAUSE_BAD_COUNT: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_ATOMICS_PAUSE_BAD_COUNT",
          "Atomics.pause argument must be undefined or an integer", 0, JSEXN_TYPEERR};
      return &format;
    }
#ifdef ENABLE_EXPLICIT_RESOURCE_MANAGEMENT
    case JSMSG_ERROR_WAS_SUPPRESSED: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_ERROR_WAS_SUPPRESSED",
          "An error was suppressed during disposal", 0, JSEXN_SUPPRESSEDERR};
      return &format;
    }
#endif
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
    case JSMSG_DISPOSE_NOT_CALLABLE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_DISPOSE_NOT_CALLABLE",
          "Symbol(Symbol.dispose) is not a function",
          0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_DISPOSABLE_NOT_OBJ: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_DISPOSABLE_NOT_OBJ",
          "An object is expected with `using` declarations",
          0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_TYPED_ARRAY_BAD_HEX_STRING_LENGTH: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TYPED_ARRAY_BAD_HEX_STRING_LENGTH",
          "Input string must contain hex characters in even length",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_TYPED_ARRAY_BAD_INCOMPLETE_CHUNK: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TYPED_ARRAY_BAD_INCOMPLETE_CHUNK",
          "The base64 input terminates with a single character, excluding padding (=).",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_UNDECLARED_VAR: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_UNDECLARED_VAR",
          "{0} is not defined",
          1, JSEXN_REFERENCEERR};
      return &format;
    }
    case JSMSG_SYMBOL_TO_NUMBER: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_SYMBOL_TO_NUMBER",
          "Cannot convert a Symbol value to a number",
          0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_BIGINT_TO_NUMBER: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BIGINT_TO_NUMBER",
          "Cannot convert a BigInt value to a number",
          0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_BIGINT_TOO_LARGE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BIGINT_TOO_LARGE",
          "Maximum BigInt size exceeded",
          0, JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_BIGINT_NEGATIVE_EXPONENT: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BIGINT_NEGATIVE_EXPONENT",
          "Exponent must be positive",
          0, JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_BIGINT_NOT_SERIALIZABLE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BIGINT_NOT_SERIALIZABLE",
          "Do not know how to serialize a BigInt",
          0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_NESTING_GENERATOR: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_NESTING_GENERATOR",
          "Generator is already running",
          0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_EMPTY_ITERATOR_REDUCE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_EMPTY_ITERATOR_REDUCE",
          "Reduce of a done iterator with no initial value",
          0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_REINIT_THIS: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_REINIT_THIS",
          "Super constructor may only be called once",
          0, JSEXN_REFERENCEERR};
      return &format;
    }
    case JSMSG_BAD_DERIVED_RETURN: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_DERIVED_RETURN",
          "Derived constructors may only return object or undefined",
          1, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_WEAKMAP_KEY_CANT_BE_HELD_WEAKLY: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_WEAKMAP_KEY_CANT_BE_HELD_WEAKLY",
          "Invalid value used as weak map key",
          1, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_WEAKMAP_KEY_MUST_BE_AN_OBJECT: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_WEAKMAP_KEY_MUST_BE_AN_OBJECT",
          "Invalid value used as weak map key",
          1, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_WEAKSET_VAL_CANT_BE_HELD_WEAKLY: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_WEAKSET_VAL_CANT_BE_HELD_WEAKLY",
          "Invalid value used in weak set",
          1, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_WEAKSET_VAL_MUST_BE_AN_OBJECT: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_WEAKSET_VAL_MUST_BE_AN_OBJECT",
          "Invalid value used in weak set",
          1, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_NOT_A_CODEPOINT: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_NOT_A_CODEPOINT",
          "Invalid code point {0}",
          1, JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_REQUIRES_GLOBAL_REGEXP: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_REQUIRES_GLOBAL_REGEXP",
          "String.prototype.{0} called with a non-global RegExp argument",
          1, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_BUILTIN_CTOR_NO_NEW: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BUILTIN_CTOR_NO_NEW",
          "Constructor {0} requires 'new'",
          1, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_BOGUS_CONSTRUCTOR: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BOGUS_CONSTRUCTOR",
          "Abstract class {0} not directly constructable",
          1, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_TYPED_ARRAY_CALL_OR_CONSTRUCT: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_TYPED_ARRAY_CALL_OR_CONSTRUCT",
          "Abstract class TypedArray not directly constructable",
          1, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_JSON_RAW_EMPTY: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_JSON_RAW_EMPTY",
          "Invalid value for JSON.rawJSON",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_JSON_RAW_ARRAY_OR_OBJECT: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_JSON_RAW_ARRAY_OR_OBJECT",
          "Invalid value for JSON.rawJSON",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_JSON_RAW_WHITESPACE: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_JSON_RAW_WHITESPACE",
          "Invalid value for JSON.rawJSON",
          0, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_SOURCE_ARRAY_TOO_LONG: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_SOURCE_ARRAY_TOO_LONG",
          "offset is out of bounds",
          0, JSEXN_RANGEERR};
      return &format;
    }
    case JSMSG_DEFINE_BAD_INDEX: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_DEFINE_BAD_INDEX",
          "Invalid typed array index",
          0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_BAD_WEAKREF_TARGET: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_WEAKREF_TARGET",
          "WeakRef: invalid target",
          0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_BAD_TOISOSTRING_PROP: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_TOISOSTRING_PROP",
          "toISOString is not a function",
          0, JSEXN_TYPEERR};
      return &format;
    }
    case JSMSG_INCOMPATIBLE_REGEXP_GETTER: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_INCOMPATIBLE_REGEXP_GETTER",
          "RegExp.prototype.{0} getter called on non-RegExp object",
          2, JSEXN_TYPEERR};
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
    case JSMSG_CANT_DELETE_SUPER: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_CANT_DELETE_SUPER",
          "Unsupported reference to 'super'",
          0, JSEXN_REFERENCEERR};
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
    case JSMSG_BAD_REGEXP_FLAG: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BAD_REGEXP_FLAG",
          "Invalid regular expression flags",
          1, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_REDECLARED_VAR: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_REDECLARED_VAR",
          "Identifier '{1}' has already been declared",
          2, JSEXN_SYNTAXERR};
      return &format;
    }
    case JSMSG_BIGINT_INVALID_SYNTAX: {
      static constexpr JSErrorFormatString format = {
          "JSMSG_BIGINT_INVALID_SYNTAX",
          "Invalid or unexpected token",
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
