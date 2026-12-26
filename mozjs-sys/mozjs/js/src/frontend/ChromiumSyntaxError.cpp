/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * vim: set ts=8 sts=2 et sw=2 tw=80:
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The error V8 reports for a program that isn't valid.
//
// Which error that is follows from the order in which V8's parser finds errors,
// and from how it remembers some of them: an expression can turn out to be a
// pattern or the parameters of an arrow function, and only then is it known
// which of the errors in it count. Of two errors that are reported, the one that
// is earlier in the program wins. So this goes through the program like V8's
// parser does, without building a syntax tree, and like that parser it goes on
// after an error: all further tokens are illegal, which ends every loop.
//
// The functions of the parser have the names and the order of steps that V8's
// have, to make it possible to compare them.

#include "frontend/ChromiumSyntaxError.h"

#include "mozilla/HashFunctions.h"
#include "mozilla/HashTable.h"
#include "mozilla/TextUtils.h"

#include <algorithm>
#include <iterator>
#include <string.h>

#include "ds/LifoAlloc.h"
#include "frontend/FrontendContext.h"
#include "js/AllocPolicy.h"
#include "js/friend/StackLimits.h"  // js::AutoCheckRecursionLimit
#include "js/UniquePtr.h"
#include "js/Vector.h"
#include "util/Unicode.h"

// Its own namespace, since many names are also those of the engine's parser.
namespace js::frontend::chromium {

namespace {

// -----------------------------------------------------------------------------
// Messages.

#define FOR_EACH_MESSAGE(_)                                                    \
  _(None, "")                                                                  \
  _(ArgStringTerminatesParametersEarly,                                        \
    "Arg string terminates parameters early")                                  \
  _(ArgumentsDisallowed,                                                       \
    "'arguments' is not allowed in class field initializer or static "         \
    "initialization block")                                                    \
  _(AsyncFunctionInSingleStatementContext,                                     \
    "Async functions can only be declared at the top level or inside a "       \
    "block.")                                                                  \
  _(AwaitBindingIdentifier,                                                    \
    "'await' is not a valid identifier name in an async function")             \
  _(AwaitExpressionFormalParameter,                                            \
    "Illegal await-expression in formal parameters of async function")         \
  _(AwaitNotInAsyncContext,                                                    \
    "await is only valid in async functions and the top level bodies of "      \
    "modules")                                                                 \
  _(BadGetterArity, "Getter must not have any formal parameters.")             \
  _(BadSetterArity, "Setter must have exactly one formal parameter.")          \
  _(BadSetterRestParameter,                                                    \
    "Setter function argument must not be a rest parameter")                   \
  _(ConstructorClassField,                                                     \
    "Classes may not have a field named 'constructor'")                        \
  _(ConstructorIsAccessor, "Class constructor may not be an accessor")         \
  _(ConstructorIsAsync, "Class constructor may not be an async method")        \
  _(ConstructorIsGenerator, "Class constructor may not be a generator")        \
  _(ConstructorIsPrivate, "Class constructor may not be a private method")     \
  _(ContinuousNumericSeparator,                                                \
    "Only one underscore is allowed as numeric separator")                     \
  _(DeclarationMissingInitializer, "Missing initializer in % declaration")     \
  _(DeletePrivateField, "Private fields can not be deleted")                   \
  _(DuplicateConstructor, "A class may only have one constructor")             \
  _(DuplicateExport, "Duplicate export of '%'")                                \
  _(DuplicateProto,                                                            \
    "Duplicate __proto__ fields are not allowed in object literals")           \
  _(ElementAfterRest, "Rest element must be last element")                     \
  _(ForInOfLoopInitializer,                                                    \
    "% loop variable declaration may not have an initializer.")                \
  _(ForInOfLoopMultiBindings,                                                  \
    "Invalid left-hand side in % loop: Must have a single binding.")           \
  _(ForOfAsync, "The left-hand side of a for-of loop may not be 'async'.")     \
  _(ForOfLet,                                                                  \
    "The left-hand side of a for-of loop may not start with 'let'.")           \
  _(GeneratorInSingleStatementContext,                                         \
    "Generators can only be declared at the top level or inside a block.")     \
  _(HtmlCommentInModule, "HTML comments are not allowed in modules")           \
  _(IllegalBreak, "Illegal break statement")                                   \
  _(IllegalContinue,                                                           \
    "Illegal continue statement: '%' does not denote an iteration "            \
    "statement")                                                               \
  _(IllegalLanguageModeDirective,                                              \
    "Illegal '%' directive in function with non-simple parameter list")        \
  _(IllegalReturn, "Illegal return statement")                                 \
  _(ImportAttributesDuplicateKey, "Import attribute has duplicate key '%'")    \
  _(ImportCallNotNewExpression, "Cannot use new with import")                  \
  _(ImportMetaOutsideModule, "Cannot use 'import.meta' outside a module")      \
  _(ImportMissingSpecifier, "import() requires a specifier")                   \
  _(ImportOutsideModule, "Cannot use import statement outside a module")       \
  _(InvalidCoverInitializedName, "Invalid shorthand property initializer")     \
  _(InvalidDestructuringTarget, "Invalid destructuring assignment target")     \
  _(InvalidEscapedMetaProperty, "'%' must not contain escaped characters")     \
  _(InvalidEscapedReservedWord, "Keyword must not contain escaped characters") \
  _(InvalidHexEscapeSequence, "Invalid hexadecimal escape sequence")           \
  _(InvalidLhsInAssignment, "Invalid left-hand side in assignment")            \
  _(InvalidLhsInFor, "Invalid left-hand side in for-loop")                     \
  _(InvalidLhsInPostfixOp,                                                     \
    "Invalid left-hand side expression in postfix operation")                  \
  _(InvalidLhsInPrefixOp,                                                      \
    "Invalid left-hand side expression in prefix operation")                   \
  _(InvalidModuleExportName,                                                   \
    "Invalid module export name: contains unpaired surrogate")                 \
  _(InvalidOrUnexpectedToken, "Invalid or unexpected token")                   \
  _(InvalidPrivateFieldResolution,                                             \
    "Private field '%' must be declared in an enclosing class")                \
  _(InvalidPropertyBindingPattern, "Illegal property in declaration context")  \
  _(InvalidRestAssignmentPattern,                                              \
    "`...` must be followed by an assignable reference in assignment "         \
    "contexts")                                                                \
  _(InvalidRestBindingPattern,                                                 \
    "`...` must be followed by an identifier in declaration contexts")         \
  _(InvalidUnicodeEscapeSequence, "Invalid Unicode escape sequence")           \
  _(InvalidUsingInForInLoop, "Invalid 'using' in for-in loop")                 \
  _(LabelRedeclaration, "Label '%' has already been declared")                 \
  _(LetInLexicalBinding, "let is disallowed as a lexically bound name")        \
  _(MalformedArrowFunParamList, "Malformed arrow function parameter list")     \
  _(MalformedRegExpFlags, "Invalid regular expression flags")                  \
  _(MissingFunctionName, "Function statements require a function name")        \
  _(ModuleExportNameWithoutFromClause,                                         \
    "String literal module export names must be followed by a 'from' "         \
    "clause")                                                                  \
  _(ModuleExportUndefined, "Export '%' is not defined in module")              \
  _(MultipleDefaultsInSwitch,                                                  \
    "More than one default clause in switch statement")                        \
  _(NewlineAfterThrow, "Illegal newline after throw")                          \
  _(NoCatchOrFinally, "Missing catch or finally after try")                    \
  _(NoIterationStatement,                                                      \
    "Illegal continue statement: no surrounding iteration statement")          \
  _(OptionalChainingNoNew, "Invalid optional chain from new expression")       \
  _(OptionalChainingNoSuper, "Invalid optional chain from super property")     \
  _(OptionalChainingNoTemplate, "Invalid tagged template on optional chain")   \
  _(ParamAfterRest, "Rest parameter must be last formal parameter")            \
  _(ParamDupe, "Duplicate parameter name not allowed in this context")         \
  _(RestDefaultInitializer,                                                    \
    "Rest parameter may not have a default initializer")                       \
  _(SingleFunctionLiteral, "Single function literal required")                 \
  _(SloppyFunction,                                                            \
    "In non-strict mode code, functions can only be declared at top level, "   \
    "inside a block, or as the body of an if statement.")                      \
  _(StaticPrototype,                                                           \
    "Classes may not have a static property named 'prototype'")                \
  _(Strict8Or9Escape, "\\8 and \\9 are not allowed in strict mode.")           \
  _(StrictDecimalWithLeadingZero,                                              \
    "Decimals with leading zeros are not allowed in strict mode.")             \
  _(StrictDelete, "Delete of an unqualified identifier in strict mode.")       \
  _(StrictEvalArguments, "Unexpected eval or arguments in strict mode")        \
  _(StrictFunction,                                                            \
    "In strict mode code, functions can only be declared at top level or "     \
    "inside a block.")                                                         \
  _(StrictOctalEscape,                                                         \
    "Octal escape sequences are not allowed in strict mode.")                  \
  _(StrictOctalLiteral, "Octal literals are not allowed in strict mode.")      \
  _(StrictWith, "Strict mode code may not include a with statement")           \
  _(Template8Or9Escape, "\\8 and \\9 are not allowed in template strings.")    \
  _(TemplateOctalLiteral,                                                      \
    "Octal escape sequences are not allowed in template strings.")             \
  _(TrailingNumericSeparator,                                                  \
    "Numeric separators are not allowed at the end of numeric literals")       \
  _(UndefinedUnicodeCodePoint, "Undefined Unicode code-point")                 \
  _(UnexpectedEOS, "Unexpected end of input")                                  \
  _(UnexpectedEndOfArgString, "Unexpected end of arg string")                  \
  _(UnexpectedLexicalDeclaration,                                              \
    "Lexical declaration cannot appear in a single-statement context")         \
  _(UnexpectedNewTarget, "new.target expression is not allowed here")          \
  _(UnexpectedPrivateField, "Unexpected private field")                        \
  _(UnexpectedReserved, "Unexpected reserved word")                            \
  _(UnexpectedStrictReserved, "Unexpected strict mode reserved word")          \
  _(UnexpectedSuper, "'super' keyword unexpected here")                        \
  _(UnexpectedTemplateString, "Unexpected template string")                    \
  _(UnexpectedToken, "Unexpected token '%'")                                   \
  _(UnexpectedTokenIdentifier, "Unexpected identifier '%'")                    \
  _(UnexpectedTokenNumber, "Unexpected number")                                \
  _(UnexpectedTokenRegExp, "Unexpected regular expression")                    \
  _(UnexpectedTokenString, "Unexpected string")                                \
  _(UnexpectedTokenUnaryExponentiation,                                        \
    "Unary operator used immediately before exponentiation expression. "       \
    "Parenthesis must be used to disambiguate operator precedence")            \
  _(UnknownLabel, "Undefined label '%'")                                       \
  _(UnterminatedArgList, "missing ) after argument list")                      \
  _(UnterminatedRegExp, "Invalid regular expression: missing /")               \
  _(UnterminatedTemplateExpr, "Missing } in template expression")              \
  _(VarRedeclaration, "Identifier '%' has already been declared")              \
  _(YieldInParameter, "Yield expression not allowed in formal parameter")      \
  _(ZeroDigitNumericSeparator,                                                 \
    "Numeric separator can not be used after leading 0.")

enum class Message : uint8_t {
#define DEFINE_MESSAGE(name, text) name,
  FOR_EACH_MESSAGE(DEFINE_MESSAGE)
#undef DEFINE_MESSAGE
};

constexpr const char* MessageTexts[] = {
#define DEFINE_TEXT(name, text) text,
    FOR_EACH_MESSAGE(DEFINE_TEXT)
#undef DEFINE_TEXT
};

struct Location {
  int32_t begin = -1;
  int32_t end = -1;

  Location() = default;
  Location(int32_t begin, int32_t end) : begin(begin), end(end) {}

  bool isValid() const { return begin >= 0 && begin <= end; }
};

// -----------------------------------------------------------------------------
// Tokens, in the order that the ranges below rely on. The third column is the
// precedence as a binary operator.

#define FOR_EACH_TOKEN(T, K)                \
  T(TemplateSpan, nullptr, 0)               \
  T(TemplateTail, nullptr, 0)               \
  T(Period, ".", 0)                         \
  T(LeftBracket, "[", 0)                    \
  T(QuestionPeriod, "?.", 0)                \
  T(LeftParen, "(", 0)                      \
  T(RightParen, ")", 0)                     \
  T(RightBracket, "]", 0)                   \
  T(LeftBrace, "{", 0)                      \
  T(Colon, ":", 0)                          \
  T(Ellipsis, "...", 0)                     \
  T(Conditional, "?", 3)                    \
  T(Semicolon, ";", 0)                      \
  T(RightBrace, "}", 0)                     \
  T(Eos, "EOS", 0)                          \
  T(Arrow, "=>", 0)                         \
  T(Assign, "=", 2)                         \
  T(AssignNullish, "\?\?=", 2)              \
  T(AssignOr, "||=", 2)                     \
  T(AssignAnd, "&&=", 2)                    \
  T(AssignBitOr, "|=", 2)                   \
  T(AssignBitXor, "^=", 2)                  \
  T(AssignBitAnd, "&=", 2)                  \
  T(AssignShl, "<<=", 2)                    \
  T(AssignSar, ">>=", 2)                    \
  T(AssignShr, ">>>=", 2)                   \
  T(AssignMul, "*=", 2)                     \
  T(AssignDiv, "/=", 2)                     \
  T(AssignMod, "%=", 2)                     \
  T(AssignExp, "**=", 2)                    \
  T(AssignAdd, "+=", 2)                     \
  T(AssignSub, "-=", 2)                     \
  T(Comma, ",", 1)                          \
  T(Nullish, "??", 3)                       \
  T(Or, "||", 4)                            \
  T(And, "&&", 5)                           \
  T(BitOr, "|", 6)                          \
  T(BitXor, "^", 7)                         \
  T(BitAnd, "&", 8)                         \
  T(Shl, "<<", 11)                          \
  T(Sar, ">>", 11)                          \
  T(Shr, ">>>", 11)                         \
  T(Mul, "*", 13)                           \
  T(Div, "/", 13)                           \
  T(Mod, "%", 13)                           \
  T(Exp, "**", 14)                          \
  T(Add, "+", 12)                           \
  T(Sub, "-", 12)                           \
  T(Not, "!", 0)                            \
  T(BitNot, "~", 0)                         \
  K(Delete, "delete", 0)                    \
  K(TypeOf, "typeof", 0)                    \
  K(Void, "void", 0)                        \
  T(Inc, "++", 0)                           \
  T(Dec, "--", 0)                           \
  T(Eq, "==", 9)                            \
  T(EqStrict, "===", 9)                     \
  T(NotEq, "!=", 9)                         \
  T(NotEqStrict, "!==", 9)                  \
  T(LessThan, "<", 10)                      \
  T(GreaterThan, ">", 10)                   \
  T(LessThanEq, "<=", 10)                   \
  T(GreaterThanEq, ">=", 10)                \
  K(InstanceOf, "instanceof", 10)           \
  K(In, "in", 10)                           \
  K(Break, "break", 0)                      \
  K(Case, "case", 0)                        \
  K(Catch, "catch", 0)                      \
  K(Continue, "continue", 0)                \
  K(Debugger, "debugger", 0)                \
  K(Default, "default", 0)                  \
  K(Do, "do", 0)                            \
  K(Else, "else", 0)                        \
  K(Finally, "finally", 0)                  \
  K(For, "for", 0)                          \
  K(Function, "function", 0)                \
  K(If, "if", 0)                            \
  K(New, "new", 0)                          \
  K(Return, "return", 0)                    \
  K(Switch, "switch", 0)                    \
  K(Throw, "throw", 0)                      \
  K(Try, "try", 0)                          \
  K(Var, "var", 0)                          \
  K(While, "while", 0)                      \
  K(With, "with", 0)                        \
  K(This, "this", 0)                        \
  K(NullLiteral, "null", 0)                 \
  K(TrueLiteral, "true", 0)                 \
  K(FalseLiteral, "false", 0)               \
  T(Number, nullptr, 0)                     \
  T(BigInt, nullptr, 0)                     \
  T(String, nullptr, 0)                     \
  K(Super, "super", 0)                      \
  T(Identifier, nullptr, 0)                 \
  K(Get, "get", 0)                          \
  K(Set, "set", 0)                          \
  K(Using, "using", 0)                      \
  K(Of, "of", 0)                            \
  K(Accessor, "accessor", 0)                \
  K(Async, "async", 0)                      \
  K(Await, "await", 0)                      \
  K(Yield, "yield", 0)                      \
  K(Let, "let", 0)                          \
  K(Static, "static", 0)                    \
  T(FutureStrictReservedWord, nullptr, 0)   \
  T(EscapedStrictReservedWord, nullptr, 0)  \
  K(Enum, "enum", 0)                        \
  K(Class, "class", 0)                      \
  K(Const, "const", 0)                      \
  K(Export, "export", 0)                    \
  K(Extends, "extends", 0)                  \
  K(Import, "import", 0)                    \
  T(PrivateName, nullptr, 0)                \
  T(Illegal, nullptr, 0)                    \
  T(EscapedKeyword, nullptr, 0)             \
  T(Whitespace, nullptr, 0)                 \
  T(Uninitialized, nullptr, 0)              \
  T(RegExpLiteral, nullptr, 0)

enum class Token : uint8_t {
#define DEFINE_TOKEN(name, text, precedence) name,
  FOR_EACH_TOKEN(DEFINE_TOKEN, DEFINE_TOKEN)
#undef DEFINE_TOKEN
};

struct TokenProperties {
  const char* text;
  uint8_t precedence;
  bool isKeyword;
};

constexpr TokenProperties TokenTable[] = {
#define DEFINE_TOKEN(name, text, precedence) {text, precedence, false},
#define DEFINE_KEYWORD(name, text, precedence) {text, precedence, true},
    FOR_EACH_TOKEN(DEFINE_TOKEN, DEFINE_KEYWORD)
#undef DEFINE_KEYWORD
#undef DEFINE_TOKEN
};

constexpr bool IsInRange(Token token, Token first, Token last) {
  return token >= first && token <= last;
}

const char* TokenText(Token token) { return TokenTable[size_t(token)].text; }

int Precedence(Token token, bool acceptIn) {
  return token == Token::In && !acceptIn ? 0
                                         : TokenTable[size_t(token)].precedence;
}

bool IsAnyIdentifier(Token token) {
  return IsInRange(token, Token::Identifier, Token::EscapedStrictReservedWord);
}
bool IsPropertyName(Token token) {
  return TokenTable[size_t(token)].isKeyword || IsAnyIdentifier(token) ||
         token == Token::EscapedKeyword;
}
bool IsCallable(Token token) {
  return IsInRange(token, Token::Super, Token::EscapedStrictReservedWord);
}
bool IsAutoSemicolon(Token token) {
  return IsInRange(token, Token::Semicolon, Token::Eos);
}
bool IsStrictReservedWord(Token token) {
  return IsInRange(token, Token::Yield, Token::EscapedStrictReservedWord);
}
bool IsLiteral(Token token) {
  return IsInRange(token, Token::NullLiteral, Token::String);
}
bool IsMember(Token token) {
  return IsInRange(token, Token::TemplateSpan, Token::LeftBracket);
}
bool IsProperty(Token token) {
  return IsInRange(token, Token::Period, Token::LeftBracket);
}
bool IsPropertyOrCall(Token token) {
  return IsInRange(token, Token::TemplateSpan, Token::LeftParen);
}
bool IsArrowOrAssignmentOp(Token token) {
  return IsInRange(token, Token::Arrow, Token::AssignSub);
}
bool IsLogicalAssignmentOp(Token token) {
  return IsInRange(token, Token::AssignNullish, Token::AssignAnd);
}
bool IsUnaryOp(Token token) {
  return IsInRange(token, Token::Add, Token::Void);
}
bool IsCountOp(Token token) { return IsInRange(token, Token::Inc, Token::Dec); }
bool IsUnaryOrCountOp(Token token) {
  return IsInRange(token, Token::Add, Token::Dec);
}
bool IsValidIdentifier(Token token, bool isStrict, bool isGenerator,
                       bool disallowsAwait) {
  if (IsInRange(token, Token::Identifier, Token::Async)) {
    return true;
  }
  if (token == Token::Await) {
    return !disallowsAwait;
  }
  if (token == Token::Yield) {
    return !isGenerator && !isStrict;
  }
  return IsStrictReservedWord(token) && !isStrict;
}

bool IsLineTerminator(int32_t ch) {
  return ch == '\n' || ch == '\r' || ch == unicode::LINE_SEPARATOR ||
         ch == unicode::PARA_SEPARATOR;
}
bool IsSpaceOrLineTerminator(int32_t ch) {
  return ch >= 0 && ch <= 0xFFFF && unicode::IsSpace(char16_t(ch));
}
bool IsWhiteSpace(int32_t ch) {
  return IsSpaceOrLineTerminator(ch) && !IsLineTerminator(ch);
}
bool IsIdentifierStart(int32_t ch) {
  return ch >= 0 && unicode::IsIdentifierStart(char32_t(ch));
}
bool IsIdentifierPart(int32_t ch) {
  return ch >= 0 && unicode::IsIdentifierPart(char32_t(ch));
}
bool IsOctalDigit(int32_t ch) { return ch >= '0' && ch <= '7'; }
bool IsBinaryDigit(int32_t ch) { return ch == '0' || ch == '1'; }
bool IsDecimalDigit(int32_t ch) { return ch >= '0' && ch <= '9'; }
int32_t HexValue(int32_t ch) {
  return ch >= 0 && ch < 0x80 && mozilla::IsAsciiHexDigit(char16_t(ch))
             ? int32_t(mozilla::AsciiAlphanumericToNumber(char16_t(ch)))
             : -1;
}
bool IsHexDigit(int32_t ch) { return HexValue(ch) >= 0; }

Token KeywordOrIdentifier(mozilla::Span<const char16_t> name) {
  auto equals = [&](const char* text) {
    if (strlen(text) != name.size()) {
      return false;
    }
    for (size_t i = 0; i < name.size(); i++) {
      if (name[i] != char16_t(text[i])) {
        return false;
      }
    }
    return true;
  };
  for (size_t i = 0; i < std::size(TokenTable); i++) {
    if (TokenTable[i].isKeyword && equals(TokenTable[i].text)) {
      return Token(i);
    }
  }
  for (const char* word : {"implements", "interface", "package", "private",
                           "protected", "public"}) {
    if (equals(word)) {
      return Token::FutureStrictReservedWord;
    }
  }
  return Token::Identifier;
}

// -----------------------------------------------------------------------------
// The scanner.

using Characters = Vector<char16_t, 32, SystemAllocPolicy>;

struct TokenInfo {
  Token token = Token::Uninitialized;
  Location location;
  Characters literal;
  bool isAfterLineTerminator = false;
  Message invalidTemplateEscape = Message::None;
  Location invalidTemplateEscapeLocation;

  bool containsEscapes() const {
    size_t length = location.end - location.begin;
    if (token == Token::String) {
      length -= 2;
    }
    return literal.length() != length;
  }

  bool equals(const char* text) const {
    if (literal.length() != strlen(text)) {
      return false;
    }
    for (size_t i = 0; i < literal.length(); i++) {
      if (literal[i] != char16_t(text[i])) {
        return false;
      }
    }
    return true;
  }
};

class Scanner {
  static constexpr int32_t EndOfInput = -1;
  static constexpr int32_t Invalid = -2;

  mozilla::Span<const char16_t> source_;
  size_t position_ = 0;
  const bool isModule_;

  bool hasParserError_ = false;
  bool ranOutOfMemory_ = false;

  Vector<char16_t, 0, SystemAllocPolicy> sourceURL_;

  Message error_ = Message::None;
  Location errorLocation_;
  Message octalMessage_ = Message::None;
  Location octalLocation_;

  TokenInfo storage_[4];
  TokenInfo* current_ = &storage_[0];
  TokenInfo* next_ = &storage_[1];
  TokenInfo* nextNext_ = &storage_[2];
  TokenInfo* nextNextNext_ = &storage_[3];

 public:
  Scanner(mozilla::Span<const char16_t> source, bool isModule)
      : source_(source), isModule_(isModule) {
    next_->isAfterLineTerminator = true;
    scan(next_);
  }

  bool ranOutOfMemory() const { return ranOutOfMemory_; }

  mozilla::Range<const char16_t> sourceURL() const {
    return {sourceURL_.begin(), sourceURL_.length()};
  }

  Token next() {
    TokenInfo* previous = current_;
    current_ = next_;
    if (nextNext_->token == Token::Uninitialized) {
      next_ = previous;
      previous->isAfterLineTerminator = false;
      scan(previous);
    } else {
      next_ = nextNext_;
      if (nextNextNext_->token == Token::Uninitialized) {
        nextNext_ = previous;
      } else {
        nextNext_ = nextNextNext_;
        nextNextNext_ = previous;
      }
      previous->token = Token::Uninitialized;
    }
    return current_->token;
  }

  Token peek() const { return next_->token; }
  Token peekAhead() {
    if (nextNext_->token == Token::Uninitialized) {
      nextNext_->isAfterLineTerminator = false;
      scan(nextNext_);
    }
    return nextNext_->token;
  }
  Token peekAheadAhead() {
    peekAhead();
    if (nextNextNext_->token == Token::Uninitialized) {
      nextNextNext_->isAfterLineTerminator = false;
      scan(nextNextNext_);
    }
    return nextNextNext_->token;
  }

  const TokenInfo& current() const { return *current_; }
  const TokenInfo& peeked() const { return *next_; }
  const Location& location() const { return current_->location; }
  const Location& peekLocation() const { return next_->location; }

  bool hasLineTerminatorBeforeNext() const {
    return next_->isAfterLineTerminator;
  }
  bool hasLineTerminatorAfterNext() {
    peekAhead();
    return nextNext_->isAfterLineTerminator;
  }
  bool hasLineTerminatorAfterNextNext() {
    peekAheadAhead();
    return nextNextNext_->isAfterLineTerminator;
  }
  bool hasImmediateCommaOrRightBracket() const {
    return nextNext_->token == Token::Uninitialized &&
           (peekChar() == ',' || peekChar() == ']');
  }

  bool hasError() const { return error_ != Message::None; }
  Message error() const { return error_; }
  const Location& errorLocation() const { return errorLocation_; }

  Message octalMessage() const { return octalMessage_; }
  const Location& octalLocation() const { return octalLocation_; }
  void clearOctal() {
    octalMessage_ = Message::None;
    octalLocation_ = Location();
  }

  void clearInvalidTemplateEscape() {
    current_->invalidTemplateEscape = Message::None;
  }

  // From here on, everything is illegal.
  void setParserError() {
    if (hasParserError_) {
      return;
    }
    hasParserError_ = true;
    position_ = source_.size();
    for (TokenInfo& info : storage_) {
      if (info.token != Token::Uninitialized) {
        info.token = Token::Illegal;
      }
    }
  }
  bool hasParserError() const { return hasParserError_; }

  // The brace that ends an expression in a template is the next token.
  Token scanTemplateContinuation() {
    next_->location.begin = sourcePosition() - 1;
    return scanTemplateSpan(next_);
  }

  // The next token is the slash, or that and an equals sign.
  bool scanRegExpPattern() {
    bool inCharacterClass = false;
    while (peekChar() != '/' || inCharacterClass) {
      if (peekChar() == EndOfInput || IsLineTerminator(peekChar())) {
        return false;
      }
      if (peekChar() == '\\') {
        advance();
        if (peekChar() == EndOfInput || IsLineTerminator(peekChar())) {
          return false;
        }
      } else if (peekChar() == '[') {
        inCharacterClass = true;
      } else if (peekChar() == ']') {
        inCharacterClass = false;
      }
      advance();
    }
    advance();
    next_->token = Token::RegExpLiteral;
    return true;
  }

  bool scanRegExpFlags() {
    static constexpr char Flags[] = "dgimsuvy";
    uint32_t seen = 0;
    auto bit = [](char flag) {
      return uint32_t(1) << (strchr(Flags, flag) - Flags);
    };
    while (IsIdentifierPart(peekChar()) || peekChar() == '\\') {
      const int32_t ch = peekChar();
      if (ch >= 0x80 || !strchr(Flags, char(ch)) || (seen & bit(char(ch)))) {
        return false;
      }
      seen |= bit(char(ch));
      advance();
    }
    next_->location.end = sourcePosition();
    return !((seen & bit('u')) && (seen & bit('v')));
  }

 private:
  int32_t sourcePosition() const { return int32_t(position_); }

  int32_t peekChar(size_t offset = 0) const {
    return position_ + offset < source_.size() ? source_[position_ + offset]
                                               : EndOfInput;
  }

  void advance() { position_ += position_ < source_.size(); }

  bool advanceIf(int32_t ch) {
    if (peekChar() != ch) {
      return false;
    }
    advance();
    return true;
  }

  Token select(Token token) {
    advance();
    return token;
  }
  Token select(int32_t ch, Token then, Token otherwise) {
    advance();
    return advanceIf(ch) ? then : otherwise;
  }

  void addChar(TokenInfo* info, char32_t ch) {
    ranOutOfMemory_ |=
        ch > unicode::UTF16Max
            ? !info->literal.append(unicode::LeadSurrogate(ch)) ||
                  !info->literal.append(unicode::TrailSurrogate(ch))
            : !info->literal.append(char16_t(ch));
  }

  // The code point here, and how many units it has.
  int32_t codePoint(size_t* units) const {
    const int32_t ch = peekChar();
    *units = 1;
    if (ch >= 0 && unicode::IsLeadSurrogate(ch) && peekChar(1) >= 0 &&
        unicode::IsTrailSurrogate(peekChar(1))) {
      *units = 2;
      return int32_t(unicode::UTF16Decode(ch, peekChar(1)));
    }
    return ch;
  }

  // Only the first error counts.
  void reportError(Location location, Message message) {
    if (!hasError()) {
      error_ = message;
      errorLocation_ = location;
    }
  }
  void reportErrorHere(Message message) {
    reportError(Location(sourcePosition(), sourcePosition() + 1), message);
  }

  // What follows `//#` or `//@`.
  void scanMagicComment() {
    if (!IsWhiteSpace(peekChar())) {
      return;
    }
    advance();
    static constexpr char Name[] = "sourceURL";
    constexpr size_t NameLength = sizeof(Name) - 1;
    size_t length = 0;
    bool matches = true;
    for (; peekChar() != EndOfInput && !IsWhiteSpace(peekChar()) &&
           !IsLineTerminator(peekChar()) && peekChar() != '=';
         advance()) {
      matches = matches && length < NameLength && peekChar() == Name[length];
      length++;
    }
    if (!matches || length != NameLength || peekChar() != '=') {
      return;
    }
    sourceURL_.clear();
    advance();
    while (IsWhiteSpace(peekChar())) {
      advance();
    }
    for (; peekChar() != EndOfInput && !IsLineTerminator(peekChar()) &&
           !IsWhiteSpace(peekChar());
         advance()) {
      ranOutOfMemory_ |= !sourceURL_.append(char16_t(peekChar()));
    }
    while (IsWhiteSpace(peekChar())) {
      advance();
    }
    if (peekChar() != EndOfInput && !IsLineTerminator(peekChar())) {
      sourceURL_.clear();
    }
  }

  void skipLine() {
    while (peekChar() != EndOfInput && !IsLineTerminator(peekChar())) {
      advance();
    }
  }

  Token skipSingleHTMLComment() {
    if (isModule_) {
      reportErrorHere(Message::HtmlCommentInModule);
      return Token::Illegal;
    }
    skipLine();
    return Token::Whitespace;
  }

  Token skipMultiLineComment(TokenInfo* info) {
    // At the asterisk that begins it.
    advance();
    while (peekChar() != EndOfInput) {
      const int32_t ch = peekChar();
      advance();
      if (ch == '*' && peekChar() == '/') {
        advance();
        return Token::Whitespace;
      }
      if (IsLineTerminator(ch)) {
        info->isAfterLineTerminator = true;
      }
    }
    return Token::Illegal;
  }

  int32_t scanHexNumber(size_t length, bool isUnicode) {
    const int32_t begin = sourcePosition() - 2;
    int32_t value = 0;
    for (size_t i = 0; i < length; i++) {
      const int32_t digit = HexValue(peekChar());
      if (digit < 0) {
        reportError(Location(begin, begin + int32_t(length) + 2),
                    isUnicode ? Message::InvalidUnicodeEscapeSequence
                              : Message::InvalidHexEscapeSequence);
        return Invalid;
      }
      value = value * 16 + digit;
      advance();
    }
    return value;
  }

  // After `\u`.
  int32_t scanUnicodeEscape() {
    if (peekChar() != '{') {
      return scanHexNumber(4, true);
    }
    const int32_t begin = sourcePosition() - 2;
    advance();
    int32_t value = Invalid;
    for (int32_t digit; (digit = HexValue(peekChar())) >= 0; advance()) {
      value = std::max(value, 0) * 16 + digit;
      if (value > int32_t(unicode::NonBMPMax)) {
        reportError(Location(begin, sourcePosition() + 1),
                    Message::UndefinedUnicodeCodePoint);
        return Invalid;
      }
    }
    if (value == Invalid || peekChar() != '}') {
      reportErrorHere(Message::InvalidUnicodeEscapeSequence);
      return Invalid;
    }
    advance();
    return value;
  }

  // After the backslash of a string or template.
  bool scanEscape(TokenInfo* info, bool inTemplate) {
    int32_t ch = peekChar();
    advance();
    if (!inTemplate && IsLineTerminator(ch)) {
      if (ch == '\r') {
        advanceIf('\n');
      }
      return true;
    }
    switch (ch) {
      case 'u':
      case 'x':
        ch = ch == 'u' ? scanUnicodeEscape() : scanHexNumber(2, false);
        if (ch == Invalid) {
          return false;
        }
        break;
      case '0':
      case '1':
      case '2':
      case '3':
      case '4':
      case '5':
      case '6':
      case '7': {
        int32_t value = ch - '0';
        int32_t i = 0;
        for (; i < 2 && IsOctalDigit(peekChar()); i++) {
          const int32_t next = value * 8 + (peekChar() - '0');
          if (next >= 256) {
            break;
          }
          value = next;
          advance();
        }
        // `\0` that no digit follows is not an octal escape.
        if (ch != '0' || i > 0 || peekChar() == '8' || peekChar() == '9') {
          octalLocation_ =
              Location(sourcePosition() - i - 1, sourcePosition() - 1);
          octalMessage_ = inTemplate ? Message::TemplateOctalLiteral
                                     : Message::StrictOctalEscape;
        }
        ch = value;
        break;
      }
      case '8':
      case '9':
        octalLocation_ = Location(sourcePosition() - 2, sourcePosition() - 1);
        octalMessage_ = inTemplate ? Message::Template8Or9Escape
                                   : Message::Strict8Or9Escape;
        break;
      default:
        break;
    }
    if (ch >= 0) {
      addChar(info, char32_t(ch));
    }
    return true;
  }

  Token scanString(TokenInfo* info) {
    const int32_t quote = peekChar();
    advance();
    while (true) {
      const int32_t ch = peekChar();
      if (ch == '\\') {
        advance();
        if (peekChar() == EndOfInput || !scanEscape(info, false)) {
          return Token::Illegal;
        }
        continue;
      }
      if (ch == quote) {
        advance();
        return Token::String;
      }
      if (ch == EndOfInput || ch == '\n' || ch == '\r') {
        return Token::Illegal;
      }
      addChar(info, char16_t(ch));
      advance();
    }
  }

  // An invalid escape is only an error if the template has no tag, so it is kept
  // with the token.
  Token scanTemplateSpan(TokenInfo* info) {
    const Message outerError = error_;
    const Location outerErrorLocation = errorLocation_;
    const Message outerOctalMessage = octalMessage_;
    const Location outerOctalLocation = octalLocation_;
    error_ = Message::None;
    octalMessage_ = Message::None;

    auto keep = [&](Message* message, const Location& location) {
      if (*message != Message::None &&
          info->invalidTemplateEscape == Message::None) {
        info->invalidTemplateEscape = *message;
        info->invalidTemplateEscapeLocation = location;
      }
      *message = Message::None;
    };

    Token result = Token::TemplateSpan;
    info->literal.clear();
    while (true) {
      const int32_t ch = peekChar();
      if (ch == '`') {
        advance();
        result = Token::TemplateTail;
        break;
      }
      if (ch == '$' && peekChar(1) == '{') {
        advance();
        advance();
        break;
      }
      if (ch == EndOfInput) {
        break;
      }
      advance();
      if (ch == '\\') {
        if (IsLineTerminator(peekChar())) {
          if (peekChar() == '\r') {
            advance();
            advanceIf('\n');
          } else {
            advance();
          }
        } else {
          scanEscape(info, true);
          keep(&error_, errorLocation_);
          keep(&octalMessage_, octalLocation_);
        }
      }
    }

    error_ = outerError;
    errorLocation_ = outerErrorLocation;
    octalMessage_ = outerOctalMessage;
    octalLocation_ = outerOctalLocation;
    info->location.end = sourcePosition();
    info->token = result;
    return result;
  }

  bool scanDigits(bool (*isDigit)(int32_t), bool checksFirst) {
    if (checksFirst && !isDigit(peekChar())) {
      return false;
    }
    bool afterSeparator = false;
    while (isDigit(peekChar()) || peekChar() == '_') {
      afterSeparator = peekChar() == '_';
      advance();
      if (afterSeparator && peekChar() == '_') {
        reportErrorHere(Message::ContinuousNumericSeparator);
        return false;
      }
    }
    if (afterSeparator) {
      reportErrorHere(Message::TrailingNumericSeparator);
      return false;
    }
    return true;
  }

  bool scanDecimalDigits(bool allowsSeparator) {
    if (allowsSeparator) {
      return scanDigits(IsDecimalDigit, false);
    }
    while (IsDecimalDigit(peekChar())) {
      advance();
    }
    if (peekChar() == '_') {
      reportErrorHere(Message::InvalidOrUnexpectedToken);
      return false;
    }
    return true;
  }

  Token scanNumber(bool afterPeriod) {
    enum class Kind { Binary, Octal, Hex, ImplicitOctal, Decimal, LeadingZero };
    Kind kind = Kind::Decimal;
    const int32_t begin = sourcePosition();

    if (afterPeriod) {
      if (peekChar() == '_' || !scanDecimalDigits(true)) {
        return Token::Illegal;
      }
    } else {
      if (advanceIf('0')) {
        const int32_t ch = peekChar();
        if (ch == 'x' || ch == 'X') {
          advance();
          kind = Kind::Hex;
          if (!scanDigits(IsHexDigit, true)) {
            return Token::Illegal;
          }
        } else if (ch == 'o' || ch == 'O') {
          advance();
          kind = Kind::Octal;
          if (!scanDigits(IsOctalDigit, true)) {
            return Token::Illegal;
          }
        } else if (ch == 'b' || ch == 'B') {
          advance();
          kind = Kind::Binary;
          if (!scanDigits(IsBinaryDigit, true)) {
            return Token::Illegal;
          }
        } else if (IsOctalDigit(ch)) {
          kind = Kind::ImplicitOctal;
          while (IsOctalDigit(peekChar())) {
            advance();
          }
          if (peekChar() == '8' || peekChar() == '9') {
            kind = Kind::LeadingZero;
          } else {
            octalLocation_ = Location(begin, sourcePosition());
            octalMessage_ = Message::StrictOctalLiteral;
          }
        } else if (ch == '8' || ch == '9') {
          kind = Kind::LeadingZero;
        } else if (ch == '_') {
          reportErrorHere(Message::ZeroDigitNumericSeparator);
          return Token::Illegal;
        }
      }

      if (kind == Kind::Decimal || kind == Kind::LeadingZero) {
        if (!scanDecimalDigits(kind == Kind::Decimal)) {
          return Token::Illegal;
        }
        if (advanceIf('.')) {
          afterPeriod = true;
          if (peekChar() == '_' || !scanDecimalDigits(true)) {
            return Token::Illegal;
          }
        }
      }
    }

    bool isBigInt = false;
    if (peekChar() == 'n' && !afterPeriod && kind != Kind::ImplicitOctal &&
        kind != Kind::LeadingZero) {
      isBigInt = true;
      advance();
    } else if (peekChar() == 'e' || peekChar() == 'E') {
      if (kind != Kind::Decimal && kind != Kind::LeadingZero) {
        return Token::Illegal;
      }
      advance();
      if (peekChar() == '+' || peekChar() == '-') {
        advance();
      }
      if (!IsDecimalDigit(peekChar()) || !scanDecimalDigits(true)) {
        return Token::Illegal;
      }
    }

    size_t units;
    if (IsDecimalDigit(peekChar()) || peekChar() == '\\' ||
        IsIdentifierStart(codePoint(&units))) {
      return Token::Illegal;
    }
    if (kind == Kind::LeadingZero) {
      octalLocation_ = Location(begin, sourcePosition());
      octalMessage_ = Message::StrictDecimalWithLeadingZero;
    }
    return isBigInt ? Token::BigInt : Token::Number;
  }

  // The first character is known to begin an identifier, unless it is an escape.
  Token scanIdentifierOrKeyword(TokenInfo* info) {
    bool hasEscape = false;
    for (bool isFirst = true;; isFirst = false) {
      size_t units;
      int32_t ch = codePoint(&units);
      if (ch == '\\') {
        hasEscape = true;
        advance();
        if (!advanceIf('u')) {
          return Token::Illegal;
        }
        ch = scanUnicodeEscape();
        if (ch == '\\' ||
            !(isFirst ? IsIdentifierStart(ch) : IsIdentifierPart(ch))) {
          return Token::Illegal;
        }
      } else if (IsIdentifierPart(ch)) {
        position_ += units;
      } else {
        break;
      }
      addChar(info, char32_t(ch));
    }

    const Token token = KeywordOrIdentifier(
        mozilla::Span(info->literal.begin(), info->literal.length()));
    if (!hasEscape) {
      return token;
    }
    if (IsInRange(token, Token::Identifier, Token::Async)) {
      return Token::Identifier;
    }
    if (IsInRange(token, Token::Await, Token::Yield)) {
      return token;
    }
    return IsInRange(token, Token::Let, Token::FutureStrictReservedWord)
               ? Token::EscapedStrictReservedWord
               : Token::EscapedKeyword;
  }

  Token scanPrivateName(TokenInfo* info) {
    const int32_t begin = sourcePosition();
    advance();
    size_t units;
    const int32_t ch = codePoint(&units);
    if (IsIdentifierStart(ch) || ch == '\\') {
      addChar(info, '#');
      // The name is that of a keyword or not; it is no keyword here.
      TokenInfo name;
      const Token token = scanIdentifierOrKeyword(&name);
      ranOutOfMemory_ |=
          !info->literal.append(name.literal.begin(), name.literal.end());
      return token == Token::Illegal ? Token::Illegal : Token::PrivateName;
    }
    reportError(Location(begin, begin + 1), Message::InvalidOrUnexpectedToken);
    return Token::Illegal;
  }

  void scan(TokenInfo* info) {
    info->literal.clear();
    info->invalidTemplateEscape = Message::None;
    info->token = scanSingleToken(info);
    info->location.end = sourcePosition();
  }

  Token scanSingleToken(TokenInfo* info) {
    Token token;
    do {
      info->location.begin = sourcePosition();
      token = scanTokenOrSpace(info);
    } while (token == Token::Whitespace);
    return token;
  }

  Token scanTokenOrSpace(TokenInfo* info) {
    const int32_t ch = peekChar();
    switch (ch) {
      case EndOfInput:
        return hasParserError_ ? Token::Illegal : Token::Eos;
      case '(':
        return select(Token::LeftParen);
      case ')':
        return select(Token::RightParen);
      case '{':
        return select(Token::LeftBrace);
      case '}':
        return select(Token::RightBrace);
      case '[':
        return select(Token::LeftBracket);
      case ']':
        return select(Token::RightBracket);
      case ':':
        return select(Token::Colon);
      case ';':
        return select(Token::Semicolon);
      case ',':
        return select(Token::Comma);
      case '~':
        return select(Token::BitNot);
      case '?':
        advance();
        if (peekChar() == '.' && !IsDecimalDigit(peekChar(1))) {
          return select(Token::QuestionPeriod);
        }
        return peekChar() == '?'
                   ? select('=', Token::AssignNullish, Token::Nullish)
                   : Token::Conditional;
      case '"':
      case '\'':
        return scanString(info);
      case '<':
        advance();
        if (peekChar() == '=') {
          return select(Token::LessThanEq);
        }
        if (peekChar() == '<') {
          return select('=', Token::AssignShl, Token::Shl);
        }
        if (peekChar() == '!' && peekChar(1) == '-' && peekChar(2) == '-') {
          advance();
          advance();
          return skipSingleHTMLComment();
        }
        return Token::LessThan;
      case '>':
        advance();
        if (peekChar() == '=') {
          return select(Token::GreaterThanEq);
        }
        if (!advanceIf('>')) {
          return Token::GreaterThan;
        }
        if (peekChar() == '=') {
          return select(Token::AssignSar);
        }
        return peekChar() == '>' ? select('=', Token::AssignShr, Token::Shr)
                                 : Token::Sar;
      case '=':
        advance();
        if (peekChar() == '=') {
          return select('=', Token::EqStrict, Token::Eq);
        }
        return peekChar() == '>' ? select(Token::Arrow) : Token::Assign;
      case '!':
        advance();
        return peekChar() == '='
                   ? select('=', Token::NotEqStrict, Token::NotEq)
                   : Token::Not;
      case '+':
        advance();
        return peekChar() == '+'   ? select(Token::Inc)
               : peekChar() == '=' ? select(Token::AssignAdd)
                                   : Token::Add;
      case '-':
        advance();
        if (advanceIf('-')) {
          return peekChar() == '>' && info->isAfterLineTerminator
                     ? skipSingleHTMLComment()
                     : Token::Dec;
        }
        return peekChar() == '=' ? select(Token::AssignSub) : Token::Sub;
      case '*':
        advance();
        if (peekChar() == '*') {
          return select('=', Token::AssignExp, Token::Exp);
        }
        return peekChar() == '=' ? select(Token::AssignMul) : Token::Mul;
      case '%':
        return select('=', Token::AssignMod, Token::Mod);
      case '/':
        advance();
        if (peekChar() == '/') {
          advance();
          if (peekChar() == '#' || peekChar() == '@') {
            advance();
            scanMagicComment();
          }
          skipLine();
          return Token::Whitespace;
        }
        if (peekChar() == '*') {
          return skipMultiLineComment(info);
        }
        return peekChar() == '=' ? select(Token::AssignDiv) : Token::Div;
      case '&':
        advance();
        if (peekChar() == '&') {
          return select('=', Token::AssignAnd, Token::And);
        }
        return peekChar() == '=' ? select(Token::AssignBitAnd) : Token::BitAnd;
      case '|':
        advance();
        if (peekChar() == '|') {
          return select('=', Token::AssignOr, Token::Or);
        }
        return peekChar() == '=' ? select(Token::AssignBitOr) : Token::BitOr;
      case '^':
        return select('=', Token::AssignBitXor, Token::BitXor);
      case '.':
        advance();
        if (IsDecimalDigit(peekChar())) {
          return scanNumber(true);
        }
        if (peekChar() == '.' && peekChar(1) == '.') {
          advance();
          advance();
          return Token::Ellipsis;
        }
        return Token::Period;
      case '`':
        advance();
        return scanTemplateSpan(info);
      case '#':
        if (sourcePosition() == 0 && peekChar(1) == '!') {
          skipLine();
          return Token::Whitespace;
        }
        return scanPrivateName(info);
      case '\\':
        return scanIdentifierOrKeyword(info);
      default:
        break;
    }
    if (IsDecimalDigit(ch)) {
      return scanNumber(false);
    }
    size_t units;
    if (IsIdentifierStart(codePoint(&units))) {
      return scanIdentifierOrKeyword(info);
    }
    if (!IsSpaceOrLineTerminator(ch)) {
      return ch < 0x80 ? select(Token::Illegal) : Token::Illegal;
    }
    while (IsSpaceOrLineTerminator(peekChar())) {
      info->isAfterLineTerminator |= IsLineTerminator(peekChar());
      advance();
    }
    return Token::Whitespace;
  }
};

// -----------------------------------------------------------------------------
// Names and scopes.

struct Name {
  const char16_t* chars;
  size_t length;

  bool equals(const char* text) const {
    if (length != strlen(text)) {
      return false;
    }
    for (size_t i = 0; i < length; i++) {
      if (chars[i] != char16_t(text[i])) {
        return false;
      }
    }
    return true;
  }
};

struct NameHasher {
  using Lookup = mozilla::Span<const char16_t>;
  static mozilla::HashNumber hash(const Lookup& lookup) {
    return mozilla::HashString(lookup.data(), lookup.size());
  }
  static bool match(Name* const& name, const Lookup& lookup) {
    return mozilla::Span(name->chars, name->length) == lookup;
  }
};

using NameList = Vector<Name*, 4, SystemAllocPolicy>;

enum class FunctionKind : uint8_t {
  Normal,
  Module,
  BaseConstructor,
  DerivedConstructor,
  Getter,
  Setter,
  Arrow,
  AsyncArrow,
  Async,
  AsyncConciseMethod,
  AsyncConciseGeneratorMethod,
  AsyncGenerator,
  Generator,
  ConciseGeneratorMethod,
  ConciseMethod,
  ClassMembersInitializer,
  ClassStaticInitializer,
};

bool IsArrowFunction(FunctionKind kind) {
  return kind == FunctionKind::Arrow || kind == FunctionKind::AsyncArrow;
}
bool IsGeneratorFunction(FunctionKind kind) {
  return kind >= FunctionKind::AsyncConciseGeneratorMethod &&
         kind <= FunctionKind::ConciseGeneratorMethod;
}
bool IsAsyncFunction(FunctionKind kind) {
  return kind >= FunctionKind::AsyncArrow &&
         kind <= FunctionKind::AsyncGenerator;
}
bool IsConciseMethod(FunctionKind kind) {
  return kind == FunctionKind::AsyncConciseMethod ||
         kind == FunctionKind::AsyncConciseGeneratorMethod ||
         kind >= FunctionKind::ConciseGeneratorMethod;
}
bool IsAccessorFunction(FunctionKind kind) {
  return kind == FunctionKind::Getter || kind == FunctionKind::Setter;
}
bool IsClassConstructor(FunctionKind kind) {
  return kind == FunctionKind::BaseConstructor ||
         kind == FunctionKind::DerivedConstructor;
}
bool IsClassInitializer(FunctionKind kind) {
  return kind >= FunctionKind::ClassMembersInitializer;
}

// The lexical ones are first.
enum class VariableMode : uint8_t { Let, Const, Using, AwaitUsing, Var, Eval };

bool IsLexical(VariableMode mode) { return mode < VariableMode::Var; }

enum class VariableKind : uint8_t { Normal, Parameter, SloppyBlockFunction };

struct Variable {
  VariableMode mode = VariableMode::Var;
  VariableKind kind = VariableKind::Normal;
};

struct Scope;

struct Declaration {
  Name* name;
  int32_t position;
  // The block that a `var` is in, if it isn't the scope of the variable.
  Scope* nested;
};

enum class PrivateMode : uint8_t { Field, Method, Getter, Setter, Accessor };

struct PrivateMember {
  PrivateMode mode = PrivateMode::Field;
  bool isStatic = false;
};

struct PrivateReference {
  Name* name;
  int32_t position;
};

struct Scope {
  enum class Kind : uint8_t {
    Script,
    Eval,
    Module,
    Function,
    Block,
    Catch,
    With,
    Class,
  };

  Scope* const outer;
  const Kind kind;
  // Whether `var` declares here, which some blocks do as well.
  const bool isDeclarationScope;
  const FunctionKind functionKind;
  bool isStrict;
  bool isNonlinear = false;
  bool hasSimpleParameters = true;
  int32_t begin = 0;
  int32_t end = 0;

  HashMap<Name*, Variable, DefaultHasher<Name*>, SystemAllocPolicy> variables;
  Vector<Declaration, 0, SystemAllocPolicy> declarations;

  // For classes.
  bool isParsingHeritage = false;
  HashMap<Name*, PrivateMember, DefaultHasher<Name*>, SystemAllocPolicy>
      privateMembers;
  Vector<PrivateReference, 0, SystemAllocPolicy> privateReferences;

  // Whether the class around this is one whose heritage it is in, which has the
  // private names of what is around that class.
  const bool skipsOuterClass;

  Scope(Scope* outer, Kind kind, bool isDeclarationScope,
        FunctionKind functionKind)
      : outer(outer),
        kind(kind),
        isDeclarationScope(isDeclarationScope),
        functionKind(functionKind),
        isStrict(outer && outer->isStrict),
        skipsOuterClass(outer && outer->kind == Kind::Class &&
                        outer->isParsingHeritage) {}

  Variable* lookup(Name* name) {
    auto p = variables.lookup(name);
    return p ? &p->value() : nullptr;
  }

  Scope* declarationScope() {
    Scope* scope = this;
    while (!scope->isDeclarationScope) {
      scope = scope->outer;
    }
    return scope;
  }

  // The function or program that this is in, but not a mere block.
  Scope* closureScope() {
    Scope* scope = this;
    while (!scope->isDeclarationScope || scope->kind == Kind::Block) {
      scope = scope->outer;
    }
    return scope;
  }

  // What `this` belongs to.
  Scope* receiverScope() {
    Scope* scope = closureScope();
    while (scope->outer &&
           (scope->kind == Kind::Eval ||
            (scope->kind == Kind::Function &&
             IsArrowFunction(scope->functionKind)))) {
      scope = scope->outer->closureScope();
    }
    return scope;
  }

  bool bansArguments() {
    Scope* scope = receiverScope();
    return scope->kind == Kind::Function &&
           IsClassInitializer(scope->functionKind);
  }

  // The class that private names used here belong to.
  Scope* privateNameScope() {
    return kind == Kind::Class && !isParsingHeritage ? this
                                                     : outerPrivateNameScope();
  }
  Scope* outerPrivateNameScope() {
    Scope* inner = this;
    for (Scope* scope = outer; scope; inner = scope, scope = scope->outer) {
      if (scope->kind == Kind::Class && !inner->skipsOuterClass) {
        return scope;
      }
    }
    return nullptr;
  }
};

// -----------------------------------------------------------------------------
// The parser.

struct Expression {
  enum class Kind : uint8_t {
    Null,
    Failure,
    Identifier,
    Property,
    PrivateProperty,
    Pattern,
    Assignment,
    Call,
    TaggedTemplate,
    ImportCall,
    SuperCall,
    String,
    Function,
    Other,
  };

  Kind kind = Kind::Other;
  bool isParenthesized = false;
  int32_t position = -1;
  Name* name = nullptr;

  Expression() = default;
  MOZ_IMPLICIT Expression(Kind kind, int32_t position = -1,
                          Name* name = nullptr)
      : kind(kind), position(position), name(name) {}

  bool isNull() const { return kind == Kind::Null; }
  bool isFailure() const { return kind == Kind::Failure; }
  bool isIdentifier() const { return kind == Kind::Identifier; }
  bool isProperty() const {
    return kind == Kind::Property || kind == Kind::PrivateProperty;
  }
  bool isPattern() const { return kind == Kind::Pattern; }
  bool isAssignment() const { return kind == Kind::Assignment; }
};

using ExpressionKind = Expression::Kind;

enum class Statement : uint8_t { Null, Empty, String, Other };

class Parser;

// What errors in an expression mean depends on what it turns out to be.
class MOZ_STACK_CLASS ExpressionScope {
 public:
  enum class Kind : uint8_t {
    Expression,
    MaybeArrowParameters,
    MaybeAsyncArrowParameters,
    ParameterDeclaration,
    VarDeclaration,
    LexicalDeclaration,
  };

  enum { ExpressionError, PatternError, ErrorCount };

  Parser& parser;
  ExpressionScope* const parent;
  const Kind kind;
  const bool hasPossibleParameterInChain;
  const bool hasAsyncArrowInChain;

  // Where this scope's identifiers are in the parser's list.
  size_t firstVariable;

  Message messages[ErrorCount] = {Message::None, Message::None};
  Location locations[ErrorCount];

  // For what can be the parameters of an arrow function.
  Message declarationMessage = Message::None;
  Location declarationLocation;
  bool hasSimpleParameters = true;

  // For declarations.
  VariableMode mode = VariableMode::Var;
  NameList* names = nullptr;
  Location duplicateParameter;

  ExpressionScope(Parser& parser, Kind kind);
  ~ExpressionScope();

  bool canBeExpression() const {
    return kind <= Kind::MaybeAsyncArrowParameters;
  }
  bool canBeArrowParameters() const {
    return kind == Kind::MaybeArrowParameters ||
           kind == Kind::MaybeAsyncArrowParameters;
  }
  bool canBeDeclaration() const { return kind != Kind::Expression; }
  bool canBeParameterDeclaration() const {
    return canBeArrowParameters() || kind == Kind::ParameterDeclaration;
  }
  bool isCertainlyDeclaration() const {
    return kind >= Kind::ParameterDeclaration;
  }

  void clear(int index) {
    messages[index] = Message::None;
    locations[index] = Location();
  }
  void record(int index, Location location, Message message) {
    if (!locations[index].isValid()) {
      messages[index] = message;
      locations[index] = location;
    }
  }
  void validate(int index);

  void recordExpressionError(Location location, Message message) {
    if (canBeExpression()) {
      record(ExpressionError, location, message);
    }
  }
  void recordPatternError(Location location, Message message);
  void recordDeclarationError(Location location, Message message);
  void recordArrowError(Location location, Message message) {
    if (!declarationLocation.isValid()) {
      declarationLocation = location;
      declarationMessage = message;
    }
  }
  void recordParameterInitializerError(Location location, Message message);
  void recordAsyncArrowParametersError(Location location, Message message);
  void recordStrictModeParameterError(Location location, Message message);
  void recordNonSimpleParameter() {
    if (canBeArrowParameters()) {
      hasSimpleParameters = false;
    }
  }

  void validateAsPattern(const Expression& expression, int32_t begin,
                         int32_t end);
  void validateAsExpression();
  void validateArrowDeclaration();
  // Not an arrow function after all. The enclosing expression has its
  // identifiers then.
  void validateArrowHeadAsExpression();

  size_t variableCount() const;
  void discardVariablesSince(size_t index);
};

// Errors of a list are those of its elements, which are looked at one by one.
class MOZ_STACK_CLASS AccumulationScope {
  ExpressionScope* scope_;
  Message messages_[ExpressionScope::ErrorCount] = {Message::None,
                                                    Message::None};
  Location locations_[ExpressionScope::ErrorCount];

  void copy(int index) {
    messages_[index] = scope_->messages[index];
    locations_[index] = scope_->locations[index];
  }
  void copyBack(int index) {
    if (locations_[index].isValid()) {
      scope_->messages[index] = messages_[index];
      scope_->locations[index] = locations_[index];
    }
  }

 public:
  explicit AccumulationScope(ExpressionScope* scope)
      : scope_(scope->canBeExpression() ? scope : nullptr) {
    if (scope_) {
      for (int i = 0; i < ExpressionScope::ErrorCount; i++) {
        copy(i);
        scope_->clear(i);
      }
    }
  }
  ~AccumulationScope() {
    if (scope_) {
      accumulate();
      for (int i = 0; i < ExpressionScope::ErrorCount; i++) {
        copyBack(i);
      }
    }
  }

  void accumulate() {
    if (!scope_) {
      return;
    }
    for (int i = 0; i < ExpressionScope::ErrorCount; i++) {
      if (!locations_[i].isValid()) {
        copy(i);
      }
      scope_->clear(i);
    }
  }

  void validateExpression() {
    if (scope_) {
      scope_->validate(ExpressionScope::ExpressionError);
      scope_->clear(ExpressionScope::PatternError);
    }
  }

  void validateDeclaration() {
    if (!scope_) {
      return;
    }
    if (!scope_->canBeArrowParameters()) {
      validateExpression();
      return;
    }
    accumulate();
    copyBack(ExpressionScope::PatternError);
    scope_->validateArrowDeclaration();
    scope_->clear(ExpressionScope::PatternError);
    for (int i = 0; i < ExpressionScope::ErrorCount; i++) {
      messages_[i] = Message::None;
      locations_[i] = Location();
    }
  }
};

struct FormalParameters {
  Scope* scope;
  size_t count = 0;
  bool isSimple = true;
  bool hasRest = false;
  Location duplicate;
  Location strictLocation;
  Message strictMessage = Message::None;

  explicit FormalParameters(Scope* scope) : scope(scope) {}

  void setStrictError(Location location, Message message) {
    if (!strictLocation.isValid()) {
      strictLocation = location;
      strictMessage = message;
    }
  }
};

// Something that `break` or `continue` can refer to.
struct Target {
  Target* previous;
  const NameList* labels;
  const NameList* ownLabels;
  bool isForAnonymous;
  bool isIteration;
};

struct FunctionState {
  FunctionState* previous;
  Scope* scope;
  FunctionKind kind;
  Target* targets = nullptr;
};

template <typename T>
class MOZ_RAII AutoRestore {
  T& location_;
  T value_;

 public:
  AutoRestore(T& location, T value) : location_(location), value_(location) {
    location_ = value;
  }
  ~AutoRestore() { location_ = value_; }
};

enum class NameValidity : uint8_t { Skip, StrictReserved, Unknown };

enum class PropertyKind : uint8_t {
  Getter,
  Setter,
  Value,
  Shorthand,
  Assign,
  Method,
  ClassField,
  ShorthandOrClassField,
  Spread,
  NotSet,
};

struct PropertyInfo {
  AccumulationScope* accumulationScope = nullptr;
  Name* name = nullptr;
  bool isInObjectLiteral = false;
  bool isAsync = false;
  bool isGenerator = false;
  bool isComputed = false;
  bool isPrivate = false;
  bool isStatic = false;
  PropertyKind kind = PropertyKind::NotSet;

  bool setKindFromToken(Token token) {
    switch (token) {
      case Token::Colon:
        kind = PropertyKind::Value;
        return true;
      case Token::Comma:
        kind = PropertyKind::Shorthand;
        return true;
      case Token::RightBrace:
        kind = PropertyKind::ShorthandOrClassField;
        return true;
      case Token::Assign:
        kind = PropertyKind::Assign;
        return true;
      case Token::LeftParen:
        kind = PropertyKind::Method;
        return true;
      case Token::Mul:
      case Token::Semicolon:
      case Token::Eos:
        kind = PropertyKind::ClassField;
        return true;
      default:
        return false;
    }
  }
};

struct ClassInfo {
  bool hasExtends = false;
  bool hasSeenConstructor = false;
  Scope* staticScope = nullptr;
  Scope* instanceScope = nullptr;
};

struct Declarations {
  VariableMode mode = VariableMode::Var;
  size_t count = 0;
  bool firstIsIdentifier = false;
  Location firstInitializer;
  Location bindings;
};

enum class ForMode : uint8_t { In, Of };

struct ModuleExport {
  Name* exportName;
  Name* localName;
  Location location;
  bool isIndirect;
};

class MOZ_STACK_CLASS Parser {
  friend class ExpressionScope;

  FrontendContext* fc_;
  const ChromiumProgram& program_;
  Scanner scanner_;

  LifoAlloc alloc_{4096, js::MallocArena};
  HashSet<Name*, NameHasher, SystemAllocPolicy> names_;
  Vector<UniquePtr<Scope>, 16, SystemAllocPolicy> scopes_;
  Vector<UniquePtr<NameList>, 0, SystemAllocPolicy> labelLists_;
  Vector<ModuleExport, 0, SystemAllocPolicy> exports_;

  Scope* scope_ = nullptr;
  FunctionState* functionState_ = nullptr;
  ExpressionScope* expressionScope_ = nullptr;
  FormalParameters* parameters_ = nullptr;
  Vector<PrivateReference, 32, SystemAllocPolicy> variables_;

  // The arrow function whose parameters were just parsed.
  Scope* arrowScope_ = nullptr;
  Location arrowStrictLocation_;
  Message arrowStrictMessage_ = Message::None;

  bool acceptIn_ = true;
  bool isParsingDynamicFunction_;
  bool isParsingFunctionBody_ = false;
  int32_t parametersEnd_;

  // Out of memory, or too deep a nesting.
  bool isAborted_ = false;

  Message message_ = Message::None;
  Location location_;
  Name* nameArgument_ = nullptr;
  const char* textArgument_ = nullptr;

 public:
  Parser(FrontendContext* fc, mozilla::Span<const char16_t> source,
         const ChromiumProgram& program)
      : fc_(fc),
        program_(program),
        scanner_(source, program.kind == ChromiumProgram::Kind::Module),
        isParsingDynamicFunction_(program.kind ==
                                  ChromiumProgram::Kind::DynamicFunction),
        parametersEnd_(isParsingDynamicFunction_
                           ? int32_t(program.parametersEnd)
                           : -1) {}

  bool parse(ChromiumSyntaxError* error);

 private:
  bool isModule() const {
    return program_.kind == ChromiumProgram::Kind::Module;
  }
  bool hasError() const { return scanner_.hasParserError(); }

  void abort() {
    isAborted_ = true;
    scanner_.setParserError();
  }

  // An error that is entirely before the one that is known replaces it.
  void reportAt(Location location, Message message, Name* name = nullptr,
                const char* text = nullptr) {
    if (message_ == Message::None || location.end < location_.begin) {
      message_ = message;
      location_ = location;
      nameArgument_ = name;
      textArgument_ = text;
    }
    scanner_.setParserError();
  }
  void report(Message message, Name* name = nullptr) {
    reportAt(scanner_.location(), message, name);
  }
  void reportUnexpectedTokenAt(Location location, Token token);
  void reportUnexpectedToken(Token token) {
    reportUnexpectedTokenAt(scanner_.location(), token);
  }

  Name* newName(mozilla::Span<const char16_t> chars);
  Name* newName(const TokenInfo& info) {
    return newName(mozilla::Span(info.literal.begin(), info.literal.length()));
  }
  Name* currentName() { return newName(scanner_.current()); }

  Token peek() const { return scanner_.peek(); }
  Token next() { return scanner_.next(); }
  Token peekAhead() { return scanner_.peekAhead(); }
  int32_t position() const { return scanner_.location().begin; }
  int32_t endPosition() const { return scanner_.location().end; }
  int32_t peekPosition() const { return scanner_.peekLocation().begin; }
  int32_t peekEndPosition() const { return scanner_.peekLocation().end; }
  bool peekAnyIdentifier() const { return IsAnyIdentifier(peek()); }

  bool check(Token token) {
    if (peek() != token) {
      return false;
    }
    next();
    return true;
  }
  void expect(Token token) {
    const Token found = next();
    if (found != token) {
      reportUnexpectedToken(found);
    }
  }
  void expectSemicolon();
  bool peekContextualKeyword(const char* text) const {
    return peek() == Token::Identifier &&
           !scanner_.peeked().containsEscapes() &&
           scanner_.peeked().equals(text);
  }
  bool checkContextualKeyword(const char* text) {
    if (!peekContextualKeyword(text)) {
      return false;
    }
    next();
    return true;
  }
  void expectContextualKeyword(const char* text, const char* fullText = nullptr,
                               int32_t begin = -1);
  bool checkInOrOf(ForMode* mode) {
    if (check(Token::In)) {
      *mode = ForMode::In;
      return true;
    }
    if (check(Token::Of)) {
      *mode = ForMode::Of;
      return true;
    }
    return false;
  }
  bool peekInOrOf() const {
    return peek() == Token::In || peek() == Token::Of;
  }
  void checkStrictOctal(int32_t begin, int32_t end);
  void checkTemplateEscapes(bool isTagged);

  bool isStrict() const { return scope_->isStrict; }
  bool isGenerator() const { return IsGeneratorFunction(functionState_->kind); }
  bool isAsync() const { return IsAsyncFunction(functionState_->kind); }
  bool isAwaitAllowed() const {
    return isAsync() || functionState_->kind == FunctionKind::Module;
  }
  bool disallowsAwaitAsIdentifier(FunctionKind kind) const {
    return isModule() || IsAsyncFunction(kind) ||
           (kind == FunctionKind::ClassStaticInitializer &&
            scope_->declarationScope()->kind == Scope::Kind::Block);
  }
  bool isUsingAllowed() const {
    return scope_->kind != Scope::Kind::Script &&
           scope_->kind != Scope::Kind::Eval && !scope_->isNonlinear;
  }
  bool isNextUsingKeyword(bool isAwaitUsing);
  bool startsWithUsingOrAwaitUsing();
  bool isNextLetKeyword();

  // Whether the function that this is in is around the program, and unknown.
  bool isInUnknownFunction() const {
    return program_.kind == ChromiumProgram::Kind::FunctionEval &&
           scope_->receiverScope()->kind == Scope::Kind::Script;
  }

  Scope* newScope(Scope::Kind kind, bool isDeclarationScope = false,
                  FunctionKind functionKind = FunctionKind::Normal);
  Scope* newFunctionScope(FunctionKind kind) {
    return newScope(Scope::Kind::Function, true, kind);
  }

  bool declare(Name* name, VariableKind kind, VariableMode mode, Scope* scope,
               int32_t begin, int32_t end = -1);
  void declareIdentifier(Name* name, int32_t position);
  void checkConflictingVars(Scope* scope);
  Name* findDeclaredIn(Scope* names, Scope* scope, bool onlyLexical);
  void reportRedeclarationIn(Name* name, Scope* scope);
  void referencePrivateName(Name* name, int32_t position);
  void declarePrivateMember(const PropertyInfo& info);
  void resolvePrivateNames(Scope* scope);

  bool isEvalOrArguments(Name* name) const {
    return name && (name->equals("eval") || name->equals("arguments"));
  }
  bool isAssignableIdentifier(const Expression& expression) const {
    return expression.isIdentifier() &&
           !(isStrict() && isEvalOrArguments(expression.name));
  }
  bool isValidReference(const Expression& expression) const {
    return isAssignableIdentifier(expression) || expression.isProperty();
  }

  Expression identifier(Name* name, int32_t position);

  bool containsLabel(const NameList* labels, Name* name) const;
  Target* lookupBreakTarget(Name* name);
  Target* lookupContinueTarget(Name* name);
  void declareLabel(NameList** labels, NameList** ownLabels, Name* name);
  NameList* newLabelList();

  // Identifiers and names.
  bool classifyIdentifier(Token token, Name* name);
  Name* parseAndClassifyIdentifier(Token token);
  Name* parseIdentifier(FunctionKind kind);
  Name* parseIdentifier() { return parseIdentifier(functionState_->kind); }
  Name* parseNonRestrictedIdentifier();
  Name* parsePropertyName();
  Expression parsePropertyOrPrivateName(bool isAccess = true);

  // Expressions.
  Expression parseRegExpLiteral();
  Expression parseBindingPattern();
  Expression parsePrimaryExpression();
  Expression parseExpression();
  Expression parseAssignmentExpression();
  Expression parseExpressionCoverGrammar();
  Expression parseAssignmentExpressionCoverGrammar();
  Expression parseAssignmentContinuation(int32_t begin, size_t firstVariable,
                                         Expression expression);
  Expression parseArrowParametersWithRest(AccumulationScope* accumulationScope);
  Expression parseArrayLiteral();
  Expression parsePossibleSubPattern(AccumulationScope* accumulationScope);
  Expression parseProperty(PropertyInfo* info);
  bool parseSymbolAsFieldOrMethod(PropertyInfo* info);
  bool parseClassProperty(ClassInfo* classInfo, PropertyInfo* info);
  void parseMemberInitializer(ClassInfo* classInfo, bool isStatic);
  void parseClassStaticBlock(ClassInfo* classInfo);
  bool parseObjectProperty(PropertyInfo* info, bool* hasSeenProto);
  Expression parseObjectLiteral();
  size_t parseArguments(bool maybeArrow = false);
  Expression parseYieldExpression();
  Expression parseConditionalExpression();
  Expression parseLogicalExpression();
  Expression parseBinaryExpression(int precedence);
  Expression parseBinaryContinuation(int precedence, int first);
  Expression parseUnaryOrPrefixExpression();
  Expression parseAwaitExpression();
  Expression parseUnaryExpression();
  Expression parsePostfixExpression();
  Expression parseLeftHandSideExpression();
  Expression parseLeftHandSideContinuation(Expression expression);
  Expression parseNewExpression();
  Expression parseFunctionExpression();
  Expression parseAsyncFunctionLiteral();
  Expression parseMemberExpression();
  Expression parseMemberContinuation(Expression expression);
  Expression parseImportExpressions();
  Expression parseSuperExpression();
  Expression parseNewTarget();
  Expression parseTemplateLiteral(bool isTagged, int32_t position);
  Expression parseArrowFunction(FormalParameters& parameters);
  Expression parseClassExpression();
  bool parseClassLiteral(Name* name, Location nameLocation,
                         bool nameIsStrictReserved, int32_t classPosition);
  void parseClassBody(ClassInfo* classInfo);
  Expression rewriteInvalidReference(const Expression& expression,
                                     Location location, Message message,
                                     bool isEarlyError);
  void classifyParameter(Name* name, Location location);
  void classifyArrowParameter(AccumulationScope* accumulationScope,
                              int32_t begin, const Expression& parameter);
  void checkClassMethodName(Name* name, const PropertyInfo& info,
                            bool* hasSeenConstructor);
  void checkClassFieldName(Name* name, bool isStatic);

  // Functions.
  bool parseFunctionLiteral(Name* name, Location nameLocation,
                            NameValidity validity, FunctionKind kind,
                            bool isNamedExpression = false);
  void parseFormalParameter(FormalParameters* parameters);
  void parseFormalParameterList(FormalParameters* parameters);
  void parseFunctionBody(const FormalParameters& parameters, FunctionKind kind,
                         bool isExpression, Token end = Token::RightBrace);
  void validateFormalParameters(const FormalParameters& parameters,
                                bool allowsDuplicates);
  Scope* validateAndCreateArrowScope(ExpressionScope& head);

  // Statements.
  void parseStatementList(Token end);
  Statement parseStatementListItem();
  Statement parseStatement(NameList* labels, NameList* ownLabels,
                           bool allowsLabelledFunction = false);
  Statement parseBlock(NameList* labels, Scope* scope = nullptr);
  Statement parseScopedStatement(NameList* labels);
  Statement parseVariableStatement(NameList* names);
  void parseVariableDeclarations(bool isForStatement, Declarations* result,
                                 NameList* names);
  Statement parseExpressionOrLabelledStatement(NameList* labels,
                                               NameList* ownLabels,
                                               bool allowsLabelledFunction);
  Statement parseFunctionDeclaration();
  Statement parseHoistableDeclaration(int32_t position, bool isAsync,
                                      bool isGenerator, NameList* names,
                                      bool isDefaultExport);
  Statement parseHoistableDeclaration(NameList* names, bool isDefaultExport);
  Statement parseAsyncFunctionDeclaration(NameList* names,
                                          bool isDefaultExport);
  Statement parseClassDeclaration(NameList* names, bool isDefaultExport);
  Statement parseIfStatement(NameList* labels);
  Statement parseContinueStatement();
  Statement parseBreakStatement(NameList* labels);
  Statement parseReturnStatement();
  Statement parseWithStatement(NameList* labels);
  Statement parseDoWhileStatement(NameList* labels, NameList* ownLabels);
  Statement parseWhileStatement(NameList* labels, NameList* ownLabels);
  Statement parseThrowStatement();
  Statement parseSwitchStatement(NameList* labels);
  Statement parseTryStatement();
  Statement parseForStatement(NameList* labels, NameList* ownLabels);
  Statement parseForEachWithDeclarations(const Declarations& declarations,
                                         ForMode mode, NameList* labels,
                                         NameList* ownLabels, Scope* inner);
  Statement parseForEachWithoutDeclarations(ForMode mode, NameList* labels,
                                            NameList* ownLabels);
  Statement parseStandardForLoop(NameList* labels, NameList* ownLabels);
  Statement parseForAwaitStatement(NameList* labels, NameList* ownLabels);

  // Modules.
  Statement parseModuleItem();
  void parseImportDeclaration();
  void parseNamedImports();
  void parseImportAttributes();
  Statement parseExportDeclaration();
  Statement parseExportDefault();
  void parseExportStar();
  Name* parseExportSpecifierName();
  void addExport(Name* exportName, Name* localName, Location location,
                 bool isIndirect);
  void validateExports();
};

ExpressionScope::ExpressionScope(Parser& parser, Kind kind)
    : parser(parser),
      parent(parser.expressionScope_),
      kind(kind),
      hasPossibleParameterInChain(
          canBeParameterDeclaration() ||
          (parent && parent->hasPossibleParameterInChain)),
      hasAsyncArrowInChain(kind == Kind::MaybeAsyncArrowParameters ||
                           (parent && parent->canBeExpression() &&
                            parent->hasAsyncArrowInChain)),
      firstVariable(parser.variables_.length()) {
  parser.expressionScope_ = this;
  if (canBeArrowParameters()) {
    parser.arrowStrictLocation_ = Location();
  }
}

ExpressionScope::~ExpressionScope() {
  parser.expressionScope_ = parent;
  if (canBeExpression() && firstVariable < parser.variables_.length()) {
    parser.variables_.shrinkTo(firstVariable);
  }
}

size_t ExpressionScope::variableCount() const {
  return canBeExpression() ? parser.variables_.length() - firstVariable : 0;
}

void ExpressionScope::discardVariablesSince(size_t index) {
  if (canBeExpression() && variableCount() > index) {
    parser.variables_.shrinkTo(firstVariable + index);
  }
}

void ExpressionScope::validate(int index) {
  if (locations[index].isValid()) {
    parser.reportAt(locations[index], messages[index]);
  }
}

void ExpressionScope::recordPatternError(Location location, Message message) {
  if (isCertainlyDeclaration()) {
    parser.reportAt(location, message);
  } else {
    record(PatternError, location, message);
  }
}

void ExpressionScope::recordDeclarationError(Location location,
                                             Message message) {
  if (isCertainlyDeclaration()) {
    parser.reportAt(location, message);
  } else if (canBeDeclaration()) {
    recordArrowError(location, message);
  }
}

void ExpressionScope::recordParameterInitializerError(Location location,
                                                      Message message) {
  ExpressionScope* scope = this;
  while (scope->kind != Kind::ParameterDeclaration) {
    if (!scope->hasPossibleParameterInChain) {
      return;
    }
    if (scope->canBeParameterDeclaration()) {
      scope->recordArrowError(location, message);
    }
    scope = scope->parent;
    if (!scope) {
      return;
    }
  }
  parser.reportAt(location, message);
}

void ExpressionScope::recordAsyncArrowParametersError(Location location,
                                                      Message message) {
  if (!canBeExpression()) {
    return;
  }
  for (ExpressionScope* scope = this; scope; scope = scope->parent) {
    if (!scope->canBeExpression() || !scope->hasAsyncArrowInChain) {
      break;
    }
    if (scope->kind == Kind::MaybeAsyncArrowParameters) {
      scope->recordArrowError(location, message);
    }
  }
}

void ExpressionScope::recordStrictModeParameterError(Location location,
                                                     Message message) {
  if (!canBeParameterDeclaration()) {
    return;
  }
  if (kind == Kind::ParameterDeclaration) {
    if (parser.isStrict()) {
      parser.reportAt(location, message);
    } else {
      parser.parameters_->setStrictError(location, message);
    }
  } else if (parser.isStrict()) {
    recordArrowError(location, message);
  } else if (!parser.arrowStrictLocation_.isValid()) {
    parser.arrowStrictLocation_ = location;
    parser.arrowStrictMessage_ = message;
  }
}

void ExpressionScope::validateAsPattern(const Expression& expression,
                                        int32_t begin, int32_t end) {
  if (!canBeExpression()) {
    return;
  }
  validate(PatternError);
  if (expression.isParenthesized) {
    parser.reportAt(Location(begin, end), Message::InvalidDestructuringTarget);
  }
  clear(ExpressionError);
}

void ExpressionScope::validateAsExpression() {
  if (canBeExpression()) {
    validate(ExpressionError);
    clear(PatternError);
  }
}

void ExpressionScope::validateArrowDeclaration() {
  if (declarationLocation.isValid()) {
    parser.reportAt(declarationLocation, declarationMessage);
  }
  validate(PatternError);
}

void ExpressionScope::validateArrowHeadAsExpression() {
  parser.arrowStrictLocation_ = Location();
  validate(ExpressionError);
  if (parent && parent->canBeExpression()) {
    firstVariable = parser.variables_.length();
  }
}

// -----------------------------------------------------------------------------
// Errors, names and scopes.

void Parser::reportUnexpectedTokenAt(Location location, Token token) {
  Message message = Message::UnexpectedToken;
  switch (token) {
    case Token::Eos:
      message = Message::UnexpectedEOS;
      break;
    case Token::Number:
    case Token::BigInt:
      message = Message::UnexpectedTokenNumber;
      break;
    case Token::String:
      message = Message::UnexpectedTokenString;
      break;
    case Token::PrivateName:
    case Token::Identifier:
      reportAt(location, Message::UnexpectedTokenIdentifier, currentName());
      return;
    case Token::Await:
    case Token::Enum:
      message = Message::UnexpectedReserved;
      break;
    case Token::Let:
    case Token::Static:
    case Token::Yield:
    case Token::FutureStrictReservedWord:
      if (!isStrict()) {
        reportAt(location, Message::UnexpectedTokenIdentifier, currentName());
        return;
      }
      message = Message::UnexpectedStrictReserved;
      break;
    case Token::TemplateSpan:
    case Token::TemplateTail:
      message = Message::UnexpectedTemplateString;
      break;
    case Token::EscapedStrictReservedWord:
    case Token::EscapedKeyword:
      message = Message::InvalidEscapedReservedWord;
      break;
    case Token::Illegal:
      if (scanner_.hasError()) {
        message = scanner_.error();
        location = scanner_.errorLocation();
      } else {
        message = Message::InvalidOrUnexpectedToken;
      }
      break;
    case Token::RegExpLiteral:
      message = Message::UnexpectedTokenRegExp;
      break;
    default:
      break;
  }
  reportAt(location, message, nullptr, TokenText(token));
}

Name* Parser::newName(mozilla::Span<const char16_t> chars) {
  auto p = names_.lookupForAdd(chars);
  if (p) {
    return *p;
  }
  auto* name = alloc_.new_<Name>();
  auto* copy = alloc_.newArrayUninitialized<char16_t>(
      std::max(chars.size(), size_t(1)));
  if (!name || !copy) {
    abort();
    return nullptr;
  }
  std::copy_n(chars.data(), chars.size(), copy);
  name->chars = copy;
  name->length = chars.size();
  if (!names_.add(p, name)) {
    abort();
    return nullptr;
  }
  return name;
}

void Parser::expectSemicolon() {
  const Token token = peek();
  if (token == Token::Semicolon) {
    next();
    return;
  }
  if (scanner_.hasLineTerminatorBeforeNext() || IsAutoSemicolon(token)) {
    return;
  }
  if (scanner_.current().token == Token::Await && !isAsync()) {
    report(Message::AwaitNotInAsyncContext);
    return;
  }
  reportUnexpectedToken(next());
}

void Parser::expectContextualKeyword(const char* text, const char* fullText,
                                     int32_t begin) {
  expect(Token::Identifier);
  if (!scanner_.current().equals(text)) {
    reportUnexpectedToken(scanner_.current().token);
  }
  if (scanner_.current().containsEscapes()) {
    reportAt(Location(begin == -1 ? position() : begin, endPosition()),
             Message::InvalidEscapedMetaProperty, nullptr,
             fullText ? fullText : text);
  }
}

void Parser::checkStrictOctal(int32_t begin, int32_t end) {
  const Location octal = scanner_.octalLocation();
  if (octal.isValid() && begin <= octal.begin && octal.end <= end) {
    reportAt(octal, scanner_.octalMessage());
    scanner_.clearOctal();
  }
}

void Parser::checkTemplateEscapes(bool isTagged) {
  const TokenInfo& span = scanner_.current();
  if (span.invalidTemplateEscape == Message::None) {
    return;
  }
  if (!isTagged) {
    reportAt(span.invalidTemplateEscapeLocation, span.invalidTemplateEscape);
  }
  scanner_.clearInvalidTemplateEscape();
}

bool Parser::isNextUsingKeyword(bool isAwaitUsing) {
  const Token token = isAwaitUsing ? scanner_.peekAheadAhead() : peekAhead();
  if (token == Token::Of) {
    return isAwaitUsing || scanner_.peekAheadAhead() == Token::Assign;
  }
  if (token == Token::FutureStrictReservedWord ||
      token == Token::EscapedStrictReservedWord) {
    return !isStrict();
  }
  return IsAnyIdentifier(token);
}

bool Parser::startsWithUsingOrAwaitUsing() {
  if (peek() == Token::Using) {
    return !scanner_.hasLineTerminatorAfterNext() && isNextUsingKeyword(false);
  }
  return isAwaitAllowed() && peek() == Token::Await &&
         !scanner_.hasLineTerminatorAfterNext() &&
         peekAhead() == Token::Using &&
         !scanner_.hasLineTerminatorAfterNextNext() && isNextUsingKeyword(true);
}

bool Parser::isNextLetKeyword() {
  const Token token = peekAhead();
  if (token == Token::LeftBrace || token == Token::LeftBracket) {
    return true;
  }
  if (token == Token::FutureStrictReservedWord ||
      token == Token::EscapedStrictReservedWord) {
    return !isStrict();
  }
  return IsAnyIdentifier(token);
}

Scope* Parser::newScope(Scope::Kind kind, bool isDeclarationScope,
                        FunctionKind functionKind) {
  auto scope =
      js::MakeUnique<Scope>(scope_, kind, isDeclarationScope, functionKind);
  if (!scope || !scopes_.append(std::move(scope))) {
    // There is always one to return: the program's is made first.
    abort();
    return scopes_.empty() ? nullptr : scopes_.back().get();
  }
  return scopes_.back().get();
}

// Returns whether the name is new.
bool Parser::declare(Name* name, VariableKind kind, VariableMode mode,
                     Scope* scope, int32_t begin, int32_t end) {
  if (!name) {
    return true;
  }
  Scope* nested = nullptr;
  if (mode == VariableMode::Var && !scope->isDeclarationScope) {
    nested = scope;
    scope = scope->declarationScope();
  }
  bool isValid = true;
  auto p = scope->variables.lookupForAdd(name);
  const bool wasAdded = !p;
  if (wasAdded) {
    // The variables of an eval are not its own.
    const bool isDynamic = scope->kind == Scope::Kind::Eval &&
                           !scope->isStrict && mode == VariableMode::Var;
    if (!isDynamic && !scope->variables.add(p, name, Variable{mode, kind})) {
      abort();
      return true;
    }
  } else if (IsLexical(mode) || IsLexical(p->value().mode)) {
    isValid = p->value().kind == VariableKind::SloppyBlockFunction &&
              kind == VariableKind::SloppyBlockFunction;
  }
  if (!scope->declarations.append(Declaration{name, begin, nested})) {
    abort();
  }
  if (!isValid) {
    const Location location(begin, end != -1 ? end : begin + 1);
    if (kind == VariableKind::Parameter) {
      reportAt(location, Message::ParamDupe);
    } else {
      reportAt(location, Message::VarRedeclaration, name);
    }
  }
  return wasAdded;
}

// Declares |name| where the kind of the current declaration says.
void Parser::declareIdentifier(Name* name, int32_t position) {
  if (!name) {
    return;
  }
  ExpressionScope* scope = expressionScope_;
  const Location location(position, position + int32_t(name->length));
  if (scope->kind == ExpressionScope::Kind::ParameterDeclaration) {
    const bool wasAdded = declare(name, VariableKind::Parameter,
                                  VariableMode::Var, scope_, position);
    if (!wasAdded && !scope->duplicateParameter.isValid()) {
      scope->duplicateParameter = location;
    }
    return;
  }
  declare(name, VariableKind::Normal, scope->mode, scope_, position);
  if (scope->names && !scope->names->append(name)) {
    abort();
  }
  if (IsLexical(scope->mode) && name->equals("let")) {
    reportAt(location, Message::LetInLexicalBinding);
  }
}

// Whether a `var` is in a block that declares the same name.
void Parser::checkConflictingVars(Scope* scope) {
  for (const Declaration& declaration : scope->declarations) {
    if (!declaration.nested) {
      continue;
    }
    if (Variable* variable = scope->lookup(declaration.name);
        variable && variable->mode != VariableMode::Var) {
      continue;
    }
    for (Scope* current = declaration.nested; current && current != scope;
         current = current->outer) {
      if (current->kind != Scope::Kind::Catch &&
          current->lookup(declaration.name)) {
        reportAt(Location(declaration.position, declaration.position + 1),
                 Message::VarRedeclaration, declaration.name);
        return;
      }
    }
  }
}

// A name that is in |names| and that |scope| declares as well.
Name* Parser::findDeclaredIn(Scope* names, Scope* scope, bool onlyLexical) {
  for (const Declaration& declaration : names->declarations) {
    Variable* variable = scope->lookup(declaration.name);
    if (variable && names->lookup(declaration.name) &&
        (!onlyLexical || IsLexical(variable->mode))) {
      return declaration.name;
    }
  }
  return nullptr;
}

void Parser::reportRedeclarationIn(Name* name, Scope* scope) {
  for (const Declaration& declaration : scope->declarations) {
    if (declaration.name == name) {
      reportAt(Location(declaration.position,
                        declaration.position + int32_t(name->length)),
               Message::VarRedeclaration, name);
      return;
    }
  }
}

void Parser::referencePrivateName(Name* name, int32_t position) {
  Scope* scope = scope_->privateNameScope();
  if (!scope) {
    if (program_.kind != ChromiumProgram::Kind::FunctionEval) {
      reportAt(Location(position, position + 1),
               Message::InvalidPrivateFieldResolution, name);
    }
    return;
  }
  if (!scope->privateReferences.append(PrivateReference{name, position})) {
    abort();
  }
}

void Parser::declarePrivateMember(const PropertyInfo& info) {
  if (!info.name) {
    return;
  }
  PrivateMember member;
  member.isStatic = info.isStatic;
  switch (info.kind) {
    case PropertyKind::Method:
      member.mode = PrivateMode::Method;
      break;
    case PropertyKind::Getter:
      member.mode = PrivateMode::Getter;
      break;
    case PropertyKind::Setter:
      member.mode = PrivateMode::Setter;
      break;
    default:
      break;
  }
  auto p = scope_->privateMembers.lookupForAdd(info.name);
  if (!p) {
    if (!scope_->privateMembers.add(p, info.name, member)) {
      abort();
    }
    return;
  }
  PrivateMember& existing = p->value();
  const bool isPair = (existing.mode == PrivateMode::Getter &&
                       member.mode == PrivateMode::Setter) ||
                      (existing.mode == PrivateMode::Setter &&
                       member.mode == PrivateMode::Getter);
  if (isPair && existing.isStatic == member.isStatic) {
    existing.mode = PrivateMode::Accessor;
    return;
  }
  reportAt(scanner_.location(), Message::VarRedeclaration, info.name);
}

// At the end of a class. What is not one of its names can be one of a class
// around it.
void Parser::resolvePrivateNames(Scope* scope) {
  Scope* outer = scope->outerPrivateNameScope();
  for (const PrivateReference& reference : scope->privateReferences) {
    if (scope->privateMembers.has(reference.name)) {
      continue;
    }
    if (!outer) {
      if (program_.kind != ChromiumProgram::Kind::FunctionEval) {
        reportAt(Location(reference.position, reference.position + 1),
                 Message::InvalidPrivateFieldResolution, reference.name);
      }
      return;
    }
    if (!outer->privateReferences.append(reference)) {
      abort();
      return;
    }
  }
}

Expression Parser::identifier(Name* name, int32_t position) {
  if (!expressionScope_ || expressionScope_->canBeExpression()) {
    if (!variables_.append(PrivateReference{name, position})) {
      abort();
    }
  } else {
    declareIdentifier(name, position);
  }
  return Expression(ExpressionKind::Identifier, position, name);
}

NameList* Parser::newLabelList() {
  auto list = js::MakeUnique<NameList>();
  if (!list || !labelLists_.append(std::move(list))) {
    abort();
    return nullptr;
  }
  return labelLists_.back().get();
}

bool Parser::containsLabel(const NameList* labels, Name* name) const {
  return labels &&
         std::find(labels->begin(), labels->end(), name) != labels->end();
}

Target* Parser::lookupBreakTarget(Name* name) {
  for (Target* target = functionState_->targets; target;
       target = target->previous) {
    if (name ? containsLabel(target->labels, name) : target->isForAnonymous) {
      return target;
    }
  }
  return nullptr;
}

Target* Parser::lookupContinueTarget(Name* name) {
  for (Target* target = functionState_->targets; target;
       target = target->previous) {
    if (target->isIteration &&
        (!name || containsLabel(target->ownLabels, name))) {
      return target;
    }
  }
  return nullptr;
}

void Parser::declareLabel(NameList** labels, NameList** ownLabels,
                          Name* name) {
  if (containsLabel(*labels, name) || lookupBreakTarget(name)) {
    report(Message::LabelRedeclaration, name);
    return;
  }
  for (NameList** list : {labels, ownLabels}) {
    if (!*list) {
      *list = newLabelList();
    }
    if (*list && !(*list)->append(name)) {
      abort();
    }
  }
}

// -----------------------------------------------------------------------------
// Identifiers and names.

bool Parser::classifyIdentifier(Token token, Name* name) {
  if (IsInRange(token, Token::Identifier, Token::Async)) {
    if (name && name->equals("arguments") && scope_->bansArguments()) {
      report(Message::ArgumentsDisallowed);
      return false;
    }
    return true;
  }
  if (!IsValidIdentifier(token, isStrict(), isGenerator(),
                         disallowsAwaitAsIdentifier(functionState_->kind))) {
    reportUnexpectedToken(token);
    return false;
  }
  if (token == Token::Await && expressionScope_) {
    expressionScope_->recordAsyncArrowParametersError(
        scanner_.location(), Message::AwaitBindingIdentifier);
  }
  return true;
}

Name* Parser::parseAndClassifyIdentifier(Token token) {
  Name* name = currentName();
  if (!classifyIdentifier(token, name)) {
    return nullptr;
  }
  if (!IsInRange(token, Token::Identifier, Token::Async) &&
      token != Token::Await && expressionScope_) {
    expressionScope_->recordStrictModeParameterError(
        scanner_.location(), Message::UnexpectedStrictReserved);
  }
  return name;
}

Name* Parser::parseIdentifier(FunctionKind kind) {
  const Token token = next();
  if (!IsValidIdentifier(token, isStrict(), IsGeneratorFunction(kind),
                         disallowsAwaitAsIdentifier(kind))) {
    reportUnexpectedToken(token);
    return nullptr;
  }
  return currentName();
}

Name* Parser::parseNonRestrictedIdentifier() {
  Name* name = parseIdentifier();
  if (isStrict() && isEvalOrArguments(name)) {
    report(Message::StrictEvalArguments);
  }
  return name;
}

Name* Parser::parsePropertyName() {
  const Token token = next();
  if (IsPropertyName(token)) {
    return currentName();
  }
  reportUnexpectedToken(token);
  return nullptr;
}

Expression Parser::parsePropertyOrPrivateName(bool isAccess) {
  int32_t begin = position();
  const Token token = next();
  if (!isAccess) {
    begin = position();
  }
  if (IsPropertyName(token)) {
    return Expression(ExpressionKind::Property, begin);
  }
  if (token == Token::PrivateName) {
    referencePrivateName(currentName(), begin);
    return hasError() ? Expression(ExpressionKind::Failure)
                      : Expression(ExpressionKind::PrivateProperty, begin);
  }
  reportUnexpectedToken(token);
  return ExpressionKind::Failure;
}

// -----------------------------------------------------------------------------
// Expressions.

#define CHECK_RECURSION(result)              \
  AutoCheckRecursionLimit recursion(fc_);    \
  if (!recursion.checkDontReport(fc_)) {     \
    abort();                                 \
    return result;                           \
  }

Expression Parser::parseRegExpLiteral() {
  const int32_t begin = peekPosition();
  if (!scanner_.scanRegExpPattern()) {
    next();
    report(Message::UnterminatedRegExp);
    return ExpressionKind::Failure;
  }
  if (!scanner_.scanRegExpFlags()) {
    next();
    report(Message::MalformedRegExpFlags);
    return ExpressionKind::Failure;
  }
  next();
  // What is in it has been checked before.
  return Expression(ExpressionKind::Other, begin);
}

Expression Parser::parseBindingPattern() {
  const int32_t begin = peekPosition();
  const Token token = peek();
  if (IsAnyIdentifier(token)) {
    Name* name = parseAndClassifyIdentifier(next());
    return identifier(name, begin);
  }
  CHECK_RECURSION(ExpressionKind::Failure);
  if (token == Token::LeftBracket) {
    return parseArrayLiteral();
  }
  if (token == Token::LeftBrace) {
    return parseObjectLiteral();
  }
  reportUnexpectedToken(next());
  return ExpressionKind::Failure;
}

Expression Parser::parsePrimaryExpression() {
  CHECK_RECURSION(ExpressionKind::Failure);

  int32_t begin = peekPosition();
  Token token = peek();
  if (IsAnyIdentifier(token)) {
    next();
    auto kind = ExpressionScope::Kind::MaybeArrowParameters;
    if (token == Token::Async && !scanner_.hasLineTerminatorBeforeNext()) {
      if (peek() == Token::Function) {
        return parseAsyncFunctionLiteral();
      }
      if (peekAnyIdentifier() && peekAhead() == Token::Arrow) {
        token = next();
        begin = position();
        kind = ExpressionScope::Kind::MaybeAsyncArrowParameters;
      }
    }
    if (peek() == Token::Arrow) {
      ExpressionScope head(*this, kind);
      Name* name = parseAndClassifyIdentifier(token);
      classifyParameter(name, Location(begin, endPosition()));
      Expression result = identifier(name, begin);
      arrowScope_ = validateAndCreateArrowScope(head);
      return result;
    }
    Name* name = parseAndClassifyIdentifier(token);
    return identifier(name, begin);
  }

  if (IsLiteral(token)) {
    next();
    return Expression(token == Token::String ? ExpressionKind::String
                                             : ExpressionKind::Other,
                      begin);
  }

  switch (token) {
    case Token::New:
      return parseNewExpression();
    case Token::This:
      next();
      return Expression(ExpressionKind::Other, begin);
    case Token::AssignDiv:
    case Token::Div:
      return parseRegExpLiteral();
    case Token::Function:
      return parseFunctionExpression();
    case Token::Super:
      return parseSuperExpression();
    case Token::Import:
      return parseImportExpressions();
    case Token::LeftBracket:
      return parseArrayLiteral();
    case Token::LeftBrace:
      return parseObjectLiteral();
    case Token::LeftParen: {
      next();
      if (check(Token::RightParen)) {
        // `()` is only the parameters of an arrow function.
        arrowStrictLocation_ = Location();
        if (peek() != Token::Arrow) {
          reportUnexpectedToken(Token::RightParen);
        }
        arrowScope_ = newFunctionScope(FunctionKind::Arrow);
        Expression result(ExpressionKind::Other, begin);
        result.isParenthesized = true;
        return result;
      }
      ExpressionScope head(*this, ExpressionScope::Kind::MaybeArrowParameters);
      AutoRestore acceptIn(acceptIn_, true);
      Expression expression = parseExpressionCoverGrammar();
      expression.isParenthesized = true;
      expect(Token::RightParen);
      if (peek() == Token::Arrow) {
        arrowScope_ = validateAndCreateArrowScope(head);
      } else {
        head.validateArrowHeadAsExpression();
      }
      return expression;
    }
    case Token::Class:
      return parseClassExpression();
    case Token::TemplateSpan:
    case Token::TemplateTail:
      return parseTemplateLiteral(false, begin);
    default:
      break;
  }
  reportUnexpectedToken(next());
  return ExpressionKind::Failure;
}

Scope* Parser::validateAndCreateArrowScope(ExpressionScope& head) {
  Scope* scope = newFunctionScope(
      head.kind == ExpressionScope::Kind::MaybeAsyncArrowParameters
          ? FunctionKind::AsyncArrow
          : FunctionKind::Arrow);
  head.validateArrowDeclaration();
  if (hasError()) {
    return scope;
  }
  scope->hasSimpleParameters = head.hasSimpleParameters;
  const VariableMode mode =
      head.hasSimpleParameters ? VariableMode::Var : VariableMode::Let;
  for (size_t i = head.firstVariable; i < variables_.length(); i++) {
    const PrivateReference variable = variables_[i];
    if (!declare(variable.name, VariableKind::Parameter, mode, scope,
                 variable.position)) {
      reportAt(Location(variable.position,
                        variable.position + int32_t(variable.name->length)),
               Message::ParamDupe);
    }
  }
  return scope;
}

Expression Parser::parseExpression() {
  ExpressionScope scope(*this, ExpressionScope::Kind::Expression);
  AutoRestore acceptIn(acceptIn_, true);
  Expression result = parseExpressionCoverGrammar();
  scope.validate(ExpressionScope::ExpressionError);
  return result;
}

Expression Parser::parseAssignmentExpression() {
  ExpressionScope scope(*this, ExpressionScope::Kind::Expression);
  Expression result = parseAssignmentExpressionCoverGrammar();
  scope.validate(ExpressionScope::ExpressionError);
  return result;
}

Expression Parser::parseExpressionCoverGrammar() {
  AccumulationScope accumulationScope(expressionScope_);
  for (size_t count = 1;; count++) {
    if (peek() == Token::Ellipsis && expressionScope_->canBeArrowParameters()) {
      return parseArrowParametersWithRest(&accumulationScope);
    }
    const int32_t begin = peekPosition();
    Expression expression = parseAssignmentExpressionCoverGrammar();
    classifyArrowParameter(&accumulationScope, begin, expression);
    const bool isLast =
        !check(Token::Comma) ||
        // A trailing comma is allowed for parameters.
        (expressionScope_->canBeArrowParameters() &&
         peek() == Token::RightParen && peekAhead() == Token::Arrow);
    if (isLast) {
      return count == 1 ? expression
                        : Expression(expression.isFailure()
                                         ? ExpressionKind::Failure
                                         : ExpressionKind::Other,
                                     expression.position);
    }
  }
}

Expression Parser::parseArrowParametersWithRest(
    AccumulationScope* accumulationScope) {
  next();
  const Location ellipsis = scanner_.location();
  const int32_t begin = peekPosition();
  Expression pattern = parseBindingPattern();
  if (!pattern.isFailure()) {
    classifyArrowParameter(accumulationScope, begin, pattern);
  }
  expressionScope_->recordNonSimpleParameter();
  if (peek() == Token::Assign) {
    report(Message::RestDefaultInitializer);
  } else if (peek() == Token::Comma) {
    report(Message::ParamAfterRest);
  }
  if (hasError()) {
    accumulationScope->validateDeclaration();
    return ExpressionKind::Failure;
  }
  if (peek() != Token::RightParen || peekAhead() != Token::Arrow) {
    reportUnexpectedTokenAt(ellipsis, Token::Ellipsis);
    return ExpressionKind::Failure;
  }
  return Expression(ExpressionKind::Other, ellipsis.begin);
}

Expression Parser::parseArrayLiteral() {
  const int32_t begin = peekPosition();
  next();
  AccumulationScope accumulationScope(expressionScope_);
  while (!check(Token::RightBracket)) {
    Expression element;
    if (peek() == Token::Comma) {
      // A hole.
    } else if (check(Token::Ellipsis)) {
      const int32_t start = position();
      Expression argument = parsePossibleSubPattern(&accumulationScope);
      if (argument.isAssignment()) {
        expressionScope_->recordPatternError(
            Location(start, endPosition()), Message::InvalidDestructuringTarget);
      }
      if (peek() == Token::Comma) {
        expressionScope_->recordPatternError(Location(start, endPosition()),
                                             Message::ElementAfterRest);
      }
    } else if (IsLiteral(peek()) &&
               scanner_.hasImmediateCommaOrRightBracket()) {
      const int32_t start = peekPosition();
      next();
      expressionScope_->recordPatternError(Location(start, endPosition()),
                                           Message::InvalidDestructuringTarget);
    } else {
      element = parsePossibleSubPattern(&accumulationScope);
    }
    if (peek() != Token::RightBracket) {
      expect(Token::Comma);
      if (element.isFailure() || hasError()) {
        return ExpressionKind::Failure;
      }
    }
  }
  return Expression(ExpressionKind::Pattern, begin);
}

Expression Parser::parsePossibleSubPattern(
    AccumulationScope* accumulationScope) {
  if (accumulationScope) {
    accumulationScope->accumulate();
  }
  const int32_t begin = peekPosition();
  AutoRestore acceptIn(acceptIn_, true);
  const size_t firstVariable = expressionScope_->variableCount();
  Expression result = parseAssignmentExpressionCoverGrammar();
  const Location location(begin, endPosition());
  if (result.isIdentifier()) {
    if (result.isParenthesized) {
      expressionScope_->recordDeclarationError(
          location, Message::InvalidDestructuringTarget);
    }
    if (!isAssignableIdentifier(result)) {
      expressionScope_->recordPatternError(location,
                                           Message::StrictEvalArguments);
    }
    classifyParameter(result.name, location);
  } else if (result.isProperty()) {
    expressionScope_->recordDeclarationError(
        location, Message::InvalidPropertyBindingPattern);
    if (accumulationScope) {
      accumulationScope->validateExpression();
    }
    expressionScope_->discardVariablesSince(firstVariable);
  } else if (result.isParenthesized ||
             (!result.isPattern() && !result.isAssignment())) {
    if (accumulationScope) {
      accumulationScope->validateExpression();
    }
    expressionScope_->recordPatternError(location,
                                         Message::InvalidDestructuringTarget);
  }
  return result;
}

void Parser::classifyParameter(Name* name, Location location) {
  if (isEvalOrArguments(name)) {
    expressionScope_->recordStrictModeParameterError(
        location, Message::StrictEvalArguments);
  }
}

void Parser::classifyArrowParameter(AccumulationScope* accumulationScope,
                                    int32_t begin,
                                    const Expression& parameter) {
  const Location location(begin, endPosition());
  if (parameter.isParenthesized ||
      !(parameter.isIdentifier() || parameter.isPattern() ||
        parameter.isAssignment())) {
    accumulationScope->validateExpression();
    expressionScope_->recordDeclarationError(
        location, Message::InvalidDestructuringTarget);
    return;
  }
  accumulationScope->accumulate();
  if (parameter.isIdentifier()) {
    classifyParameter(parameter.name, location);
  } else {
    expressionScope_->recordNonSimpleParameter();
  }
}

Expression Parser::parseProperty(PropertyInfo* info) {
  if (check(Token::Async)) {
    const Token token = peek();
    if ((token != Token::Mul && info->setKindFromToken(token)) ||
        scanner_.hasLineTerminatorBeforeNext()) {
      info->name = currentName();
      return Expression(ExpressionKind::String, position());
    }
    info->isAsync = true;
    info->kind = PropertyKind::Method;
  }

  if (check(Token::Mul)) {
    info->isGenerator = true;
    info->kind = PropertyKind::Method;
  }

  if (info->kind == PropertyKind::NotSet &&
      (peek() == Token::Get || peek() == Token::Set)) {
    const Token token = next();
    if (info->setKindFromToken(peek())) {
      info->name = currentName();
      return Expression(ExpressionKind::String, position());
    }
    info->kind =
        token == Token::Get ? PropertyKind::Getter : PropertyKind::Setter;
  }

  const int32_t begin = peekPosition();
  switch (peek()) {
    case Token::PrivateName:
      info->isPrivate = true;
      next();
      if (info->kind == PropertyKind::NotSet) {
        info->setKindFromToken(peek());
      }
      info->name = currentName();
      if (info->isInObjectLiteral) {
        reportUnexpectedToken(Token::PrivateName);
        info->kind = PropertyKind::NotSet;
        return ExpressionKind::Failure;
      }
      break;
    case Token::String:
      next();
      info->name = currentName();
      break;
    case Token::Number:
    case Token::BigInt:
      next();
      break;
    case Token::LeftBracket: {
      info->isComputed = true;
      next();
      AutoRestore acceptIn(acceptIn_, true);
      Expression expression = parseAssignmentExpression();
      expect(Token::RightBracket);
      if (info->kind == PropertyKind::NotSet) {
        info->setKindFromToken(peek());
      }
      return expression;
    }
    case Token::Ellipsis:
      if (info->kind == PropertyKind::NotSet) {
        next();
        const int32_t start = peekPosition();
        Expression expression = parsePossibleSubPattern(info->accumulationScope);
        info->kind = PropertyKind::Spread;
        if (!expression.isIdentifier() && !expression.isProperty()) {
          if (info->accumulationScope) {
            info->accumulationScope->validateExpression();
          }
          const Location location(start, endPosition());
          expressionScope_->recordDeclarationError(
              location, Message::InvalidRestBindingPattern);
          expressionScope_->recordPatternError(
              location, Message::InvalidRestAssignmentPattern);
        }
        if (peek() == Token::Comma) {
          expressionScope_->recordPatternError(scanner_.location(),
                                               Message::ElementAfterRest);
        }
        return expression;
      }
      [[fallthrough]];
    default:
      info->name = parsePropertyName();
      break;
  }

  if (info->kind == PropertyKind::NotSet) {
    info->setKindFromToken(peek());
  }
  return Expression(ExpressionKind::String, begin);
}

// Whether the token that was just read is the name of a member.
bool Parser::parseSymbolAsFieldOrMethod(PropertyInfo* info) {
  if (peek() == Token::LeftParen) {
    info->kind = PropertyKind::Method;
    info->name = currentName();
    return true;
  }
  if (peek() == Token::Assign || IsAutoSemicolon(peek())) {
    info->name = currentName();
    return true;
  }
  return false;
}

static FunctionKind MethodKind(const PropertyInfo& info) {
  return info.isAsync && info.isGenerator
             ? FunctionKind::AsyncConciseGeneratorMethod
         : info.isAsync     ? FunctionKind::AsyncConciseMethod
         : info.isGenerator ? FunctionKind::ConciseGeneratorMethod
                            : FunctionKind::ConciseMethod;
}

bool Parser::parseClassProperty(ClassInfo* classInfo, PropertyInfo* info) {
  const Token nameToken = peek();
  int32_t namePosition = peekPosition();
  Expression name(ExpressionKind::String, namePosition);
  if (nameToken == Token::Static) {
    next();
    namePosition = peekPosition();
    name.position = position();
    if (!parseSymbolAsFieldOrMethod(info)) {
      info->isStatic = true;
      name = parseProperty(info);
    }
  } else {
    name = parseProperty(info);
  }

  switch (info->kind) {
    case PropertyKind::Assign:
    case PropertyKind::ClassField:
    case PropertyKind::ShorthandOrClassField:
    case PropertyKind::NotSet:
      if (!info->isComputed) {
        checkClassFieldName(info->name, info->isStatic);
      }
      parseMemberInitializer(classInfo, info->isStatic);
      expectSemicolon();
      info->kind = PropertyKind::ClassField;
      return true;

    case PropertyKind::Method:
    case PropertyKind::Getter:
    case PropertyKind::Setter: {
      if (!info->isComputed) {
        checkClassMethodName(info->name, *info, &classInfo->hasSeenConstructor);
      }
      FunctionKind kind = info->kind == PropertyKind::Getter
                              ? FunctionKind::Getter
                          : info->kind == PropertyKind::Setter
                              ? FunctionKind::Setter
                              : MethodKind(*info);
      if (info->kind == PropertyKind::Method && !info->isStatic &&
          info->name && info->name->equals("constructor")) {
        classInfo->hasSeenConstructor = true;
        kind = classInfo->hasExtends ? FunctionKind::DerivedConstructor
                                     : FunctionKind::BaseConstructor;
      }
      return parseFunctionLiteral(info->name, scanner_.location(),
                                  NameValidity::Skip, kind);
    }

    case PropertyKind::Value:
    case PropertyKind::Shorthand:
    case PropertyKind::Spread:
      reportUnexpectedTokenAt(
          Location(namePosition, std::max(namePosition, name.position)),
          nameToken);
      return false;
  }
  MOZ_CRASH("invalid kind of property");
}

void Parser::checkClassMethodName(Name* name, const PropertyInfo& info,
                                  bool* hasSeenConstructor) {
  if (!name) {
    return;
  }
  if (name->equals("#constructor")) {
    report(Message::ConstructorIsPrivate);
  } else if (info.isStatic) {
    if (name->equals("prototype")) {
      report(Message::StaticPrototype);
    }
  } else if (name->equals("constructor")) {
    if (info.isGenerator || info.isAsync || info.kind != PropertyKind::Method) {
      report(info.isGenerator ? Message::ConstructorIsGenerator
             : info.isAsync   ? Message::ConstructorIsAsync
                              : Message::ConstructorIsAccessor);
    } else if (*hasSeenConstructor) {
      report(Message::DuplicateConstructor);
    } else {
      *hasSeenConstructor = true;
    }
  }
}

void Parser::checkClassFieldName(Name* name, bool isStatic) {
  if (!name) {
    return;
  }
  if (isStatic && name->equals("prototype")) {
    report(Message::StaticPrototype);
  } else if (name->equals("constructor") || name->equals("#constructor")) {
    report(Message::ConstructorClassField);
  }
}

void Parser::parseMemberInitializer(ClassInfo* classInfo, bool isStatic) {
  AutoRestore<ExpressionScope*> expressionScope(expressionScope_, nullptr);
  Scope*& scope =
      isStatic ? classInfo->staticScope : classInfo->instanceScope;
  if (!scope) {
    scope = newFunctionScope(isStatic ? FunctionKind::ClassStaticInitializer
                                      : FunctionKind::ClassMembersInitializer);
  }
  if (!check(Token::Assign)) {
    return;
  }
  FunctionState state{functionState_, scope, scope->functionKind};
  AutoRestore functionState(functionState_, &state);
  AutoRestore currentScope(scope_, scope);
  AutoRestore acceptIn(acceptIn_, true);
  parseAssignmentExpression();
}

void Parser::parseClassStaticBlock(ClassInfo* classInfo) {
  next();
  if (!classInfo->staticScope) {
    classInfo->staticScope =
        newFunctionScope(FunctionKind::ClassStaticInitializer);
  }
  Scope* scope = classInfo->staticScope;
  FunctionState state{functionState_, scope, scope->functionKind};
  AutoRestore functionState(functionState_, &state);
  AutoRestore currentScope(scope_, scope);
  AutoRestore<ExpressionScope*> expressionScope(expressionScope_, nullptr);
  AutoRestore acceptIn(acceptIn_, true);
  Scope* block = newScope(Scope::Kind::Block, true);
  parseBlock(nullptr, block);
  checkConflictingVars(block);
}

// Returns false after an error.
bool Parser::parseObjectProperty(PropertyInfo* info, bool* hasSeenProto) {
  const Token nameToken = peek();
  const Location nameLocation = scanner_.peekLocation();
  parseProperty(info);

  switch (info->kind) {
    case PropertyKind::Spread:
      return true;

    case PropertyKind::Value:
      if (!info->isComputed && scanner_.current().equals("__proto__")) {
        if (*hasSeenProto) {
          expressionScope_->recordExpressionError(scanner_.location(),
                                                  Message::DuplicateProto);
        }
        *hasSeenProto = true;
      }
      next();
      parsePossibleSubPattern(info->accumulationScope);
      return true;

    case PropertyKind::Assign:
    case PropertyKind::ShorthandOrClassField:
    case PropertyKind::Shorthand: {
      if (!classifyIdentifier(nameToken, info->name)) {
        return false;
      }
      Expression left = identifier(info->name, nameLocation.begin);
      if (!isAssignableIdentifier(left)) {
        expressionScope_->recordPatternError(nameLocation,
                                             Message::StrictEvalArguments);
      }
      if (check(Token::Assign)) {
        {
          AutoRestore acceptIn(acceptIn_, true);
          parseAssignmentExpression();
        }
        expressionScope_->recordExpressionError(
            Location(nameLocation.begin, endPosition()),
            Message::InvalidCoverInitializedName);
      }
      return true;
    }

    case PropertyKind::Method:
    case PropertyKind::Getter:
    case PropertyKind::Setter: {
      expressionScope_->recordPatternError(
          Location(nameLocation.begin, endPosition()),
          Message::InvalidDestructuringTarget);
      const FunctionKind kind =
          info->kind == PropertyKind::Getter   ? FunctionKind::Getter
          : info->kind == PropertyKind::Setter ? FunctionKind::Setter
                                               : MethodKind(*info);
      parseFunctionLiteral(info->name, scanner_.location(), NameValidity::Skip,
                           kind);
      return true;
    }

    case PropertyKind::ClassField:
    case PropertyKind::NotSet:
      reportUnexpectedToken(next());
      return false;
  }
  MOZ_CRASH("invalid kind of property");
}

Expression Parser::parseObjectLiteral() {
  const int32_t begin = peekPosition();
  next();
  AccumulationScope accumulationScope(expressionScope_);
  bool hasSeenProto = false;
  while (!check(Token::RightBrace)) {
    PropertyInfo info;
    info.accumulationScope = &accumulationScope;
    info.isInObjectLiteral = true;
    if (!parseObjectProperty(&info, &hasSeenProto)) {
      return ExpressionKind::Failure;
    }
    if (peek() != Token::RightBrace) {
      expect(Token::Comma);
    }
  }
  return Expression(ExpressionKind::Pattern, begin);
}

// Returns the number of arguments.
size_t Parser::parseArguments(bool maybeArrow) {
  next();
  AccumulationScope accumulationScope(expressionScope_);
  size_t count = 0;
  while (peek() != Token::RightParen) {
    const bool isSpread = check(Token::Ellipsis);
    const int32_t begin = peekPosition();
    AutoRestore acceptIn(acceptIn_, true);
    Expression argument = parseAssignmentExpressionCoverGrammar();
    count++;
    if (maybeArrow) {
      classifyArrowParameter(&accumulationScope, begin, argument);
      if (isSpread) {
        expressionScope_->recordNonSimpleParameter();
        if (argument.isAssignment()) {
          expressionScope_->recordDeclarationError(
              scanner_.location(), Message::RestDefaultInitializer);
        }
        if (peek() == Token::Comma) {
          expressionScope_->recordDeclarationError(scanner_.peekLocation(),
                                                   Message::ParamAfterRest);
        }
      }
    } else {
      accumulationScope.validateExpression();
    }
    if (!check(Token::Comma)) {
      break;
    }
  }
  const Location location = scanner_.location();
  if (!check(Token::RightParen)) {
    reportAt(location, Message::UnterminatedArgList);
  }
  return count;
}

Expression Parser::parseAssignmentExpressionCoverGrammar() {
  const int32_t begin = peekPosition();
  if (peek() == Token::Yield && isGenerator()) {
    return parseYieldExpression();
  }
  const size_t firstVariable = expressionScope_->variableCount();
  Expression expression = parseConditionalExpression();
  if (!IsArrowOrAssignmentOp(peek())) {
    return expression;
  }
  return parseAssignmentContinuation(begin, firstVariable, expression);
}

Expression Parser::parseAssignmentContinuation(int32_t begin,
                                               size_t firstVariable,
                                               Expression expression) {
  const Token op = peek();
  if (op == Token::Arrow) {
    if (!expression.isIdentifier() && !expression.isParenthesized) {
      reportAt(Location(expression.position == -1 ? begin : expression.position,
                        position()),
               Message::MalformedArrowFunParamList);
      return ExpressionKind::Failure;
    }
    Scope* scope = arrowScope_;
    if (!scope) {
      abort();
      return ExpressionKind::Failure;
    }
    scope->begin = begin;
    FormalParameters parameters(scope);
    parameters.setStrictError(arrowStrictLocation_, arrowStrictMessage_);
    parameters.isSimple = scope->hasSimpleParameters;
    arrowScope_ = nullptr;
    arrowStrictLocation_ = Location();
    return parseArrowFunction(parameters);
  }

  const Location location(begin, endPosition());
  if (isAssignableIdentifier(expression)) {
    if (expression.isParenthesized) {
      expressionScope_->recordDeclarationError(
          location, Message::InvalidDestructuringTarget);
    }
  } else if (expression.isProperty()) {
    expressionScope_->recordDeclarationError(
        location, Message::InvalidPropertyBindingPattern);
    expressionScope_->validateAsExpression();
    expressionScope_->discardVariablesSince(firstVariable);
  } else if (expression.isPattern() && op == Token::Assign) {
    if (expression.isParenthesized) {
      reportAt(location, expressionScope_->isCertainlyDeclaration()
                             ? Message::InvalidDestructuringTarget
                             : Message::InvalidLhsInAssignment);
    }
    expressionScope_->validateAsPattern(expression, begin, endPosition());
  } else {
    expressionScope_->validateAsExpression();
    expression = rewriteInvalidReference(expression, location,
                                         Message::InvalidLhsInAssignment,
                                         IsLogicalAssignmentOp(op));
  }

  next();
  const int32_t opPosition = position();
  parseAssignmentExpression();
  if (op != Token::Assign) {
    expressionScope_->recordPatternError(Location(begin, endPosition()),
                                         Message::InvalidDestructuringTarget);
  }
  return Expression(ExpressionKind::Assignment, opPosition);
}

Expression Parser::rewriteInvalidReference(const Expression& expression,
                                           Location location, Message message,
                                           bool isEarlyError) {
  if (expression.isIdentifier()) {
    reportAt(location, Message::StrictEvalArguments);
    return ExpressionKind::Failure;
  }
  if (expression.kind == ExpressionKind::Call && !isEarlyError && !isStrict()) {
    // Throws when it runs.
    expressionScope_->recordPatternError(location,
                                         Message::InvalidDestructuringTarget);
    return Expression(ExpressionKind::Property, location.begin);
  }
  reportAt(location, message);
  return ExpressionKind::Failure;
}

Expression Parser::parseYieldExpression() {
  const int32_t begin = peekPosition();
  expressionScope_->recordParameterInitializerError(
      scanner_.peekLocation(), Message::YieldInParameter);
  next();
  if (scanner_.current().containsEscapes()) {
    reportUnexpectedToken(Token::EscapedKeyword);
  }
  CHECK_RECURSION(ExpressionKind::Failure);
  if (!scanner_.hasLineTerminatorBeforeNext()) {
    const bool isDelegating = check(Token::Mul);
    switch (peek()) {
      case Token::Eos:
      case Token::Semicolon:
      case Token::RightBrace:
      case Token::RightBracket:
      case Token::RightParen:
      case Token::Colon:
      case Token::Comma:
      case Token::In:
        if (!isDelegating) {
          break;
        }
        [[fallthrough]];
      default:
        parseAssignmentExpression();
        break;
    }
  }
  return Expression(ExpressionKind::Other, begin);
}

Expression Parser::parseConditionalExpression() {
  const int32_t begin = peekPosition();
  Expression expression = parseLogicalExpression();
  if (peek() != Token::Conditional) {
    return expression;
  }
  // A chain is no recursion.
  while (check(Token::Conditional)) {
    {
      AutoRestore acceptIn(acceptIn_, true);
      parseAssignmentExpression();
    }
    expect(Token::Colon);

    ExpressionScope scope(*this, ExpressionScope::Kind::Expression);
    const int32_t otherBegin = peekPosition();
    if (peek() == Token::Yield && isGenerator()) {
      parseYieldExpression();
    } else {
      const size_t firstVariable = scope.variableCount();
      Expression other = parseLogicalExpression();
      if (IsArrowOrAssignmentOp(peek())) {
        parseAssignmentContinuation(otherBegin, firstVariable, other);
        scope.validate(ExpressionScope::ExpressionError);
        break;
      }
    }
    scope.validate(ExpressionScope::ExpressionError);
  }
  return Expression(ExpressionKind::Other, begin);
}

Expression Parser::parseLogicalExpression() {
  Expression expression = parseBinaryExpression(6);
  if (peek() == Token::And || peek() == Token::Or) {
    return parseBinaryContinuation(4, Precedence(peek(), acceptIn_));
  }
  while (peek() == Token::Nullish) {
    next();
    expression = Expression(ExpressionKind::Other, peekPosition());
    parseBinaryExpression(6);
  }
  return expression;
}

Expression Parser::parseBinaryContinuation(int precedence, int first) {
  Expression result;
  do {
    while (Precedence(peek(), acceptIn_) == first) {
      result.position = peekPosition();
      const Token op = next();
      parseBinaryExpression(op == Token::Exp ? first : first + 1);
    }
    first--;
  } while (first >= precedence);
  return result;
}

Expression Parser::parseBinaryExpression(int precedence) {
  if (peek() == Token::PrivateName) {
    // Only as in `#name in object`.
    parsePropertyOrPrivateName(false);
    const int first = Precedence(peek(), acceptIn_);
    if (peek() != Token::In || first < precedence) {
      reportUnexpectedToken(Token::PrivateName);
      return ExpressionKind::Failure;
    }
    return parseBinaryContinuation(precedence, first);
  }
  Expression expression = parseUnaryExpression();
  const int first = Precedence(peek(), acceptIn_);
  return first >= precedence ? parseBinaryContinuation(precedence, first)
                             : expression;
}

Expression Parser::parseUnaryOrPrefixExpression() {
  const Token op = next();
  const int32_t begin = position();
  CHECK_RECURSION(ExpressionKind::Failure);

  const int32_t operandBegin = peekPosition();
  Expression expression = parseUnaryExpression();
  if (IsUnaryOp(op)) {
    if (op == Token::Delete) {
      if (expression.isIdentifier() && isStrict()) {
        report(Message::StrictDelete);
        return ExpressionKind::Failure;
      }
      if (expression.kind == ExpressionKind::PrivateProperty) {
        report(Message::DeletePrivateField);
        return ExpressionKind::Failure;
      }
    }
    if (peek() == Token::Exp) {
      reportAt(Location(begin, peekEndPosition()),
               Message::UnexpectedTokenUnaryExponentiation);
      return ExpressionKind::Failure;
    }
    return Expression(ExpressionKind::Other, begin);
  }
  if (!isValidReference(expression)) {
    expressionScope_->validateAsExpression();
    rewriteInvalidReference(expression, Location(operandBegin, endPosition()),
                            Message::InvalidLhsInPrefixOp, false);
  }
  return Expression(ExpressionKind::Other, position());
}

Expression Parser::parseAwaitExpression() {
  expressionScope_->recordParameterInitializerError(
      scanner_.peekLocation(), Message::AwaitExpressionFormalParameter);
  const int32_t begin = peekPosition();
  next();
  if (scanner_.current().containsEscapes()) {
    reportUnexpectedToken(Token::EscapedKeyword);
  }
  CHECK_RECURSION(ExpressionKind::Failure);
  parseUnaryExpression();
  if (peek() == Token::Exp) {
    reportAt(Location(begin, peekEndPosition()),
             Message::UnexpectedTokenUnaryExponentiation);
    return ExpressionKind::Failure;
  }
  return Expression(ExpressionKind::Other, begin);
}

Expression Parser::parseUnaryExpression() {
  if (IsUnaryOrCountOp(peek())) {
    return parseUnaryOrPrefixExpression();
  }
  if (isAwaitAllowed() && peek() == Token::Await) {
    return parseAwaitExpression();
  }
  return parsePostfixExpression();
}

Expression Parser::parsePostfixExpression() {
  const int32_t begin = peekPosition();
  Expression expression = parseLeftHandSideExpression();
  if (!IsCountOp(peek()) || scanner_.hasLineTerminatorBeforeNext()) {
    return expression;
  }
  if (!isValidReference(expression)) {
    expressionScope_->validateAsExpression();
    rewriteInvalidReference(expression, Location(begin, endPosition()),
                            Message::InvalidLhsInPostfixOp, false);
  }
  next();
  return Expression(ExpressionKind::Other, position());
}

Expression Parser::parseLeftHandSideExpression() {
  Expression expression = parseMemberExpression();
  return IsPropertyOrCall(peek()) ? parseLeftHandSideContinuation(expression)
                                  : expression;
}

Expression Parser::parseLeftHandSideContinuation(Expression expression) {
  if (peek() == Token::LeftParen && expression.isIdentifier() &&
      scanner_.current().token == Token::Async &&
      !scanner_.hasLineTerminatorBeforeNext()) {
    const int32_t begin = position();
    size_t argumentCount;
    {
      ExpressionScope head(*this,
                           ExpressionScope::Kind::MaybeAsyncArrowParameters);
      argumentCount = parseArguments(true);
      if (peek() == Token::Arrow) {
        arrowScope_ = validateAndCreateArrowScope(head);
      } else {
        expression = Expression(ExpressionKind::Call, begin);
        head.validateArrowHeadAsExpression();
      }
    }
    if (peek() == Token::Arrow) {
      // `async` is no identifier here.
      if (expressionScope_->variableCount() > 0) {
        expressionScope_->discardVariablesSince(
            expressionScope_->variableCount() - 1);
      }
      Expression result(ExpressionKind::Other, begin);
      result.isParenthesized = true;
      return result;
    }
    if (!IsPropertyOrCall(peek())) {
      return expression;
    }
  }

  bool isInChain = false;
  bool isOptional = false;
  do {
    switch (peek()) {
      case Token::QuestionPeriod: {
        if (isOptional) {
          reportUnexpectedToken(peek());
          return ExpressionKind::Failure;
        }
        next();
        isOptional = true;
        isInChain = true;
        if (IsPropertyOrCall(peek())) {
          continue;
        }
        expression = parsePropertyOrPrivateName();
        break;
      }
      case Token::LeftBracket: {
        next();
        const int32_t begin = position();
        parseExpression();
        expression = Expression(ExpressionKind::Property, begin);
        expect(Token::RightBracket);
        break;
      }
      case Token::Period:
        if (isOptional) {
          reportUnexpectedToken(next());
          return ExpressionKind::Failure;
        }
        next();
        expression = parsePropertyOrPrivateName();
        break;
      case Token::LeftParen: {
        const int32_t begin = IsCallable(scanner_.current().token)
                                  ? position()
                                  : peekPosition();
        parseArguments();
        expression = Expression(ExpressionKind::Call, begin);
        break;
      }
      default:
        if (isInChain) {
          reportAt(scanner_.peekLocation(),
                   Message::OptionalChainingNoTemplate);
          return ExpressionKind::Failure;
        }
        expression = parseTemplateLiteral(true, position());
        break;
    }
    isOptional = false;
  } while (IsPropertyOrCall(peek()));
  return isInChain ? Expression(ExpressionKind::Other, expression.position)
                   : expression;
}

Expression Parser::parseNewExpression() {
  next();
  const int32_t begin = position();
  CHECK_RECURSION(ExpressionKind::Failure);
  Expression result;
  if (peek() == Token::Import) {
    result = parseImportExpressions();
    if (result.kind == ExpressionKind::ImportCall) {
      report(Message::ImportCallNotNewExpression);
      return ExpressionKind::Failure;
    }
    result = parseMemberContinuation(result);
  } else if (peek() == Token::Period) {
    result = parseNewTarget();
    return parseMemberContinuation(result);
  } else {
    result = parseMemberExpression();
    if (result.kind == ExpressionKind::SuperCall) {
      report(Message::UnexpectedSuper);
      return ExpressionKind::Failure;
    }
  }
  if (peek() == Token::LeftParen) {
    parseArguments();
    return parseMemberContinuation(Expression(ExpressionKind::Other, begin));
  }
  if (peek() == Token::QuestionPeriod) {
    reportAt(scanner_.peekLocation(), Message::OptionalChainingNoNew);
    return ExpressionKind::Failure;
  }
  return Expression(ExpressionKind::Other, begin);
}

Expression Parser::parseFunctionExpression() {
  next();
  const int32_t begin = position();
  const FunctionKind kind =
      check(Token::Mul) ? FunctionKind::Generator : FunctionKind::Normal;
  Name* name = nullptr;
  const bool isStrictReserved = IsStrictReservedWord(peek());
  Location nameLocation;
  if (isParsingDynamicFunction_) {
    next();
  } else if (peekAnyIdentifier()) {
    name = parseIdentifier(kind);
    nameLocation = scanner_.location();
  }
  const bool isValid = parseFunctionLiteral(
      name, nameLocation,
      isStrictReserved ? NameValidity::StrictReserved : NameValidity::Unknown,
      kind);
  return Expression(
      isValid ? ExpressionKind::Function : ExpressionKind::Failure, begin);
}

Expression Parser::parseAsyncFunctionLiteral() {
  const int32_t begin = position();
  next();
  const FunctionKind kind = check(Token::Mul) ? FunctionKind::AsyncGenerator
                                              : FunctionKind::Async;
  Name* name = nullptr;
  const bool isStrictReserved = IsStrictReservedWord(peek());
  if (isParsingDynamicFunction_) {
    next();
  } else if (peekAnyIdentifier()) {
    name = parseIdentifier(kind);
  }
  const bool isValid = parseFunctionLiteral(
      name, scanner_.location(),
      isStrictReserved ? NameValidity::StrictReserved : NameValidity::Unknown,
      kind);
  return Expression(
      isValid ? ExpressionKind::Function : ExpressionKind::Failure, begin);
}

Expression Parser::parseMemberExpression() {
  return parseMemberContinuation(parsePrimaryExpression());
}

Expression Parser::parseMemberContinuation(Expression expression) {
  while (IsMember(peek())) {
    switch (peek()) {
      case Token::LeftBracket: {
        next();
        const int32_t begin = position();
        parseExpression();
        expression = Expression(ExpressionKind::Property, begin);
        expect(Token::RightBracket);
        break;
      }
      case Token::Period:
        next();
        expression = parsePropertyOrPrivateName();
        break;
      default:
        expression = parseTemplateLiteral(
            true, scanner_.current().token == Token::Identifier
                      ? position()
                      : peekPosition());
        break;
    }
  }
  return expression;
}

Expression Parser::parseImportExpressions() {
  next();
  const int32_t begin = position();
  if (check(Token::Period)) {
    expectContextualKeyword("meta", "import.meta", begin);
    if (!isModule()) {
      report(Message::ImportMetaOutsideModule);
      return ExpressionKind::Failure;
    }
    return Expression(ExpressionKind::Other, begin);
  }
  if (peek() != Token::LeftParen) {
    if (isModule()) {
      reportUnexpectedToken(next());
    } else {
      report(Message::ImportOutsideModule);
    }
    return ExpressionKind::Failure;
  }
  next();
  if (peek() == Token::RightParen) {
    report(Message::ImportMissingSpecifier);
    return ExpressionKind::Failure;
  }
  AutoRestore acceptIn(acceptIn_, true);
  parseAssignmentExpression();
  if (check(Token::Comma)) {
    if (check(Token::RightParen)) {
      return Expression(ExpressionKind::ImportCall, begin);
    }
    parseAssignmentExpression();
    check(Token::Comma);
  }
  expect(Token::RightParen);
  return Expression(ExpressionKind::ImportCall, begin);
}

Expression Parser::parseSuperExpression() {
  next();
  const int32_t begin = position();
  const FunctionKind kind = scope_->receiverScope()->functionKind;
  if (isInUnknownFunction()) {
    if (IsProperty(peek())) {
      return Expression(ExpressionKind::Other, begin);
    }
    if (peek() == Token::LeftParen) {
      return Expression(ExpressionKind::SuperCall, begin);
    }
  } else if (IsConciseMethod(kind) || IsAccessorFunction(kind) ||
             IsClassConstructor(kind)) {
    if (IsProperty(peek())) {
      if (peek() == Token::Period && peekAhead() == Token::PrivateName) {
        next();
        next();
        report(Message::UnexpectedPrivateField);
        return ExpressionKind::Failure;
      }
      return Expression(ExpressionKind::Other, begin);
    }
    if (peek() == Token::QuestionPeriod) {
      next();
      report(Message::OptionalChainingNoSuper);
      return ExpressionKind::Failure;
    }
    if (peek() == Token::LeftParen &&
        kind == FunctionKind::DerivedConstructor) {
      return Expression(ExpressionKind::SuperCall, begin);
    }
  }
  report(Message::UnexpectedSuper);
  return ExpressionKind::Failure;
}

Expression Parser::parseNewTarget() {
  const int32_t begin = position();
  next();
  expectContextualKeyword("target", "new.target", begin);
  if (scope_->receiverScope()->kind != Scope::Kind::Function &&
      !isInUnknownFunction()) {
    report(Message::UnexpectedNewTarget);
    return ExpressionKind::Failure;
  }
  return Expression(ExpressionKind::Other, begin);
}

Expression Parser::parseTemplateLiteral(bool isTagged, int32_t begin) {
  const Expression result(isTagged ? ExpressionKind::TaggedTemplate
                                   : ExpressionKind::Other,
                          begin);
  if (check(Token::TemplateTail)) {
    checkTemplateEscapes(isTagged);
    return result;
  }
  next();
  checkTemplateEscapes(isTagged);
  Token token;
  do {
    const int32_t expressionBegin = peekPosition();
    parseExpression();
    if (peek() != Token::RightBrace) {
      reportAt(Location(expressionBegin, peekPosition()),
               Message::UnterminatedTemplateExpr);
      return ExpressionKind::Failure;
    }
    token = scanner_.scanTemplateContinuation();
    next();
    checkTemplateEscapes(isTagged);
  } while (token == Token::TemplateSpan);
  return result;
}

Expression Parser::parseArrowFunction(FormalParameters& parameters) {
  if (scanner_.hasLineTerminatorBeforeNext()) {
    reportUnexpectedTokenAt(scanner_.peekLocation(), Token::Arrow);
    return ExpressionKind::Failure;
  }
  const FunctionKind kind = parameters.scope->functionKind;
  {
    FunctionState state{functionState_, parameters.scope, kind};
    AutoRestore functionState(functionState_, &state);
    AutoRestore currentScope(scope_, parameters.scope);
    next();
    const bool isExpression = !check(Token::LeftBrace);
    AutoRestore<ExpressionScope*> expressionScope(expressionScope_, nullptr);
    parseFunctionBody(parameters, kind, isExpression);
    if (isStrict()) {
      checkStrictOctal(parameters.scope->begin, endPosition());
    }
  }
  return Expression(ExpressionKind::Other, parameters.scope->begin);
}

Expression Parser::parseClassExpression() {
  next();
  const int32_t begin = position();
  Name* name = nullptr;
  Location nameLocation;
  bool isStrictReserved = false;
  if (peekAnyIdentifier()) {
    name = parseAndClassifyIdentifier(next());
    nameLocation = scanner_.location();
    isStrictReserved = IsStrictReservedWord(scanner_.current().token);
  }
  return parseClassLiteral(name, nameLocation, isStrictReserved, begin)
             ? Expression(ExpressionKind::Other, begin)
             : Expression(ExpressionKind::Failure);
}

bool Parser::parseClassLiteral(Name* name, Location nameLocation,
                               bool nameIsStrictReserved,
                               int32_t classPosition) {
  CHECK_RECURSION(false);
  if (name) {
    if (nameIsStrictReserved) {
      reportAt(nameLocation, Message::UnexpectedStrictReserved);
      return false;
    }
    if (isEvalOrArguments(name)) {
      reportAt(nameLocation, Message::StrictEvalArguments);
      return false;
    }
  }

  Scope* scope = newScope(Scope::Kind::Class);
  AutoRestore currentScope(scope_, scope);
  scope->isStrict = true;
  scope->begin = classPosition;

  ClassInfo classInfo;
  if (check(Token::Extends)) {
    scope->isParsingHeritage = true;
    ExpressionScope expressionScope(*this, ExpressionScope::Kind::Expression);
    parseLeftHandSideExpression();
    expressionScope.validate(ExpressionScope::ExpressionError);
    scope->isParsingHeritage = false;
    classInfo.hasExtends = true;
  }
  expect(Token::LeftBrace);
  parseClassBody(&classInfo);
  checkStrictOctal(scope->begin, scope->end);
  resolvePrivateNames(scope);
  return !hasError();
}

void Parser::parseClassBody(ClassInfo* classInfo) {
  while (peek() != Token::RightBrace) {
    if (check(Token::Semicolon)) {
      continue;
    }
    if (peek() == Token::Static && peekAhead() == Token::LeftBrace) {
      parseClassStaticBlock(classInfo);
      continue;
    }
    PropertyInfo info;
    parseClassProperty(classInfo, &info);
    if (hasError()) {
      return;
    }
    if (info.isPrivate) {
      declarePrivateMember(info);
    }
  }
  checkStrictOctal(scope_->begin, peekEndPosition());
  expect(Token::RightBrace);
  scope_->end = endPosition();
}

// -----------------------------------------------------------------------------
// Functions.

// Returns false after an error.
bool Parser::parseFunctionLiteral(Name* name, Location nameLocation,
                                  NameValidity validity, FunctionKind kind,
                                  bool isNamedExpression) {
  CHECK_RECURSION(false);

  Scope* scope = newFunctionScope(kind);
  if (!check(Token::LeftParen)) {
    reportUnexpectedToken(next());
    return false;
  }
  scope->begin = position();

  {
    AutoRestore<ExpressionScope*> expressionScope(expressionScope_, nullptr);
    FunctionState state{functionState_, scope, kind};
    AutoRestore functionState(functionState_, &state);
    AutoRestore currentScope(scope_, scope);

    const int32_t expectedEnd = parametersEnd_;
    if (isParsingDynamicFunction_) {
      parametersEnd_ = -1;
      isParsingDynamicFunction_ = false;
    }
    const Token end =
        isParsingFunctionBody_ ? Token::Eos : Token::RightBrace;
    isParsingFunctionBody_ = false;

    FormalParameters parameters(scope);
    {
      ExpressionScope declarations(
          *this, ExpressionScope::Kind::ParameterDeclaration);
      parseFormalParameterList(&parameters);
      if (expectedEnd != -1) {
        const int32_t end = peekPosition();
        if (end < expectedEnd) {
          reportAt(Location(end, end + 1),
                   Message::ArgStringTerminatesParametersEarly);
          return false;
        }
        if (end > expectedEnd) {
          reportAt(Location(expectedEnd - 2, expectedEnd),
                   Message::UnexpectedEndOfArgString);
          return false;
        }
      }
      expect(Token::RightParen);
      const Location location(scope->begin, endPosition());
      if (kind == FunctionKind::Getter) {
        if (parameters.count != 0) {
          reportAt(location, Message::BadGetterArity);
        }
      } else if (kind == FunctionKind::Setter) {
        if (parameters.count != 1) {
          reportAt(location, Message::BadSetterArity);
        }
        if (parameters.hasRest) {
          reportAt(location, Message::BadSetterRestParameter);
        }
      }
      expect(Token::LeftBrace);
      parameters.duplicate = declarations.duplicateParameter;
    }
    parseFunctionBody(parameters, kind, false, end);
  }

  if (name && validity != NameValidity::Skip && scope->isStrict) {
    if (isEvalOrArguments(name)) {
      reportAt(nameLocation, Message::StrictEvalArguments);
    } else if (validity == NameValidity::StrictReserved) {
      reportAt(nameLocation, Message::UnexpectedStrictReserved);
    }
  }
  if (scope->isStrict) {
    checkStrictOctal(scope->begin, scope->end);
  }
  return !hasError();
}

void Parser::parseFormalParameterList(FormalParameters* parameters) {
  AutoRestore currentParameters(parameters_, parameters);
  if (peek() == Token::RightParen) {
    return;
  }
  while (true) {
    parameters->hasRest = check(Token::Ellipsis);
    parseFormalParameter(parameters);
    if (parameters->hasRest) {
      parameters->isSimple = false;
      if (peek() == Token::Comma) {
        reportAt(scanner_.peekLocation(), Message::ParamAfterRest);
        return;
      }
      break;
    }
    if (!check(Token::Comma) || peek() == Token::RightParen) {
      break;
    }
  }
}

void Parser::parseFormalParameter(FormalParameters* parameters) {
  const int32_t begin = peekPosition();
  Expression pattern = parseBindingPattern();
  if (pattern.isIdentifier()) {
    classifyParameter(pattern.name, Location(begin, endPosition()));
  } else {
    parameters->isSimple = false;
  }
  if (check(Token::Assign)) {
    parameters->isSimple = false;
    if (parameters->hasRest) {
      report(Message::RestDefaultInitializer);
      return;
    }
    AutoRestore acceptIn(acceptIn_, true);
    parseAssignmentExpression();
  }
  parameters->count++;
}

void Parser::validateFormalParameters(const FormalParameters& parameters,
                                      bool allowsDuplicates) {
  if (!allowsDuplicates && parameters.duplicate.isValid()) {
    reportAt(parameters.duplicate, Message::ParamDupe);
  }
  if (isStrict() && parameters.strictLocation.isValid()) {
    reportAt(parameters.strictLocation, parameters.strictMessage);
  }
}

void Parser::parseFunctionBody(const FormalParameters& parameters,
                               FunctionKind kind, bool isExpression,
                               Token end) {
  CHECK_RECURSION();
  Scope* functionScope = parameters.scope;
  Scope* innerScope = functionScope;
  functionScope->hasSimpleParameters = parameters.isSimple;
  if (!parameters.isSimple) {
    if (hasError()) {
      return;
    }
    innerScope = newScope(Scope::Kind::Block, true);
    innerScope->begin = position();
    innerScope->hasSimpleParameters = false;
  }

  {
    AutoRestore currentScope(scope_, innerScope);
    if (isExpression) {
      parseAssignmentExpression();
    } else {
      AutoRestore acceptIn(acceptIn_, true);
      parseStatementList(end);
      if (isStrict()) {
        checkStrictOctal(functionScope->begin, peekEndPosition());
      }
      expect(end);
    }
  }
  scope_->end = endPosition();

  checkConflictingVars(innerScope);
  bool allowsDuplicates = false;
  if (parameters.isSimple) {
    allowsDuplicates = !functionScope->isStrict && !IsConciseMethod(kind);
  } else {
    functionScope->isStrict = innerScope->isStrict;
    innerScope->end = endPosition();
    if (Name* conflict = findDeclaredIn(functionScope, innerScope, true)) {
      reportRedeclarationIn(conflict, innerScope);
    }
  }
  validateFormalParameters(parameters, allowsDuplicates);
}

// -----------------------------------------------------------------------------
// Statements.

void Parser::parseStatementList(Token end) {
  while (peek() == Token::String) {
    const Location location = scanner_.peekLocation();
    const bool isUseStrict =
        scanner_.peeked().equals("use strict") &&
        location.end - location.begin == int32_t(strlen("'use strict'"));
    const Statement statement = parseStatementListItem();
    if (statement == Statement::Null) {
      return;
    }
    if (statement != Statement::String) {
      break;
    }
    if (isUseStrict) {
      scope_->isStrict = true;
      if (!scope_->hasSimpleParameters) {
        reportAt(location, Message::IllegalLanguageModeDirective, nullptr,
                 "use strict");
        return;
      }
    }
  }
  while (peek() != end) {
    if (parseStatementListItem() == Statement::Null) {
      return;
    }
  }
}

Statement Parser::parseStatementListItem() {
  switch (peek()) {
    case Token::Function:
      return parseHoistableDeclaration(nullptr, false);
    case Token::Class:
      next();
      return parseClassDeclaration(nullptr, false);
    case Token::Var:
    case Token::Const:
      return parseVariableStatement(nullptr);
    case Token::Let:
      if (isNextLetKeyword()) {
        return parseVariableStatement(nullptr);
      }
      break;
    case Token::Using:
      if (isUsingAllowed() && !scanner_.hasLineTerminatorAfterNext() &&
          IsAnyIdentifier(peekAhead())) {
        return parseVariableStatement(nullptr);
      }
      break;
    case Token::Await:
      if (isAwaitAllowed() && isUsingAllowed() &&
          !scanner_.hasLineTerminatorAfterNext() &&
          peekAhead() == Token::Using &&
          !scanner_.hasLineTerminatorAfterNextNext() &&
          IsAnyIdentifier(scanner_.peekAheadAhead())) {
        return parseVariableStatement(nullptr);
      }
      break;
    case Token::Async:
      if (peekAhead() == Token::Function &&
          !scanner_.hasLineTerminatorAfterNext()) {
        next();
        return parseAsyncFunctionDeclaration(nullptr, false);
      }
      break;
    default:
      break;
  }
  return parseStatement(nullptr, nullptr, true);
}

Statement Parser::parseStatement(NameList* labels, NameList* ownLabels,
                                 bool allowsLabelledFunction) {
  switch (peek()) {
    case Token::LeftBrace:
      return parseBlock(labels);
    case Token::Semicolon:
      next();
      return Statement::Empty;
    case Token::If:
      return parseIfStatement(labels);
    case Token::Do:
      return parseDoWhileStatement(labels, ownLabels);
    case Token::While:
      return parseWhileStatement(labels, ownLabels);
    case Token::For:
      return isAwaitAllowed() && peekAhead() == Token::Await
                 ? parseForAwaitStatement(labels, ownLabels)
                 : parseForStatement(labels, ownLabels);
    case Token::Continue:
      return parseContinueStatement();
    case Token::Break:
      return parseBreakStatement(labels);
    case Token::Return:
      return parseReturnStatement();
    case Token::Throw:
      return parseThrowStatement();
    case Token::Try: {
      if (!labels) {
        return parseTryStatement();
      }
      Target target{functionState_->targets, labels, nullptr, false, false};
      AutoRestore targets(functionState_->targets, &target);
      parseTryStatement();
      return Statement::Other;
    }
    case Token::With:
      return parseWithStatement(labels);
    case Token::Switch:
      return parseSwitchStatement(labels);
    case Token::Function:
      reportAt(scanner_.peekLocation(),
               isStrict() ? Message::StrictFunction : Message::SloppyFunction);
      return Statement::Null;
    case Token::Debugger:
      next();
      expectSemicolon();
      return Statement::Other;
    case Token::Var:
      return parseVariableStatement(nullptr);
    case Token::Async:
      if (!scanner_.hasLineTerminatorAfterNext() &&
          peekAhead() == Token::Function) {
        reportAt(scanner_.peekLocation(),
                 Message::AsyncFunctionInSingleStatementContext);
        return Statement::Null;
      }
      [[fallthrough]];
    default:
      return parseExpressionOrLabelledStatement(labels, ownLabels,
                                                allowsLabelledFunction);
  }
}

Statement Parser::parseBlock(NameList* labels, Scope* scope) {
  CHECK_RECURSION(Statement::Null);
  AutoRestore currentScope(scope_,
                           scope ? scope : newScope(Scope::Kind::Block));
  scope_->begin = peekPosition();
  Target target{functionState_->targets, labels, nullptr, false, false};
  AutoRestore targets(functionState_->targets, &target);
  expect(Token::LeftBrace);
  while (peek() != Token::RightBrace) {
    if (parseStatementListItem() == Statement::Null) {
      return Statement::Other;
    }
  }
  expect(Token::RightBrace);
  scope_->end = endPosition();
  return Statement::Other;
}

Statement Parser::parseScopedStatement(NameList* labels) {
  if (isStrict() || peek() != Token::Function) {
    return parseStatement(labels, nullptr);
  }
  AutoRestore currentScope(scope_, newScope(Scope::Kind::Block));
  parseFunctionDeclaration();
  return Statement::Other;
}

Statement Parser::parseVariableStatement(NameList* names) {
  Declarations declarations;
  parseVariableDeclarations(false, &declarations, names);
  expectSemicolon();
  return Statement::Other;
}

void Parser::parseVariableDeclarations(bool isForStatement,
                                       Declarations* result, NameList* names) {
  switch (next()) {
    case Token::Var:
      result->mode = VariableMode::Var;
      break;
    case Token::Const:
      result->mode = VariableMode::Const;
      break;
    case Token::Let:
      result->mode = VariableMode::Let;
      break;
    case Token::Using:
      result->mode = VariableMode::Using;
      break;
    default:
      if (scanner_.current().containsEscapes()) {
        reportUnexpectedToken(Token::EscapedKeyword);
      }
      next();
      result->mode = VariableMode::AwaitUsing;
      break;
  }
  const VariableMode mode = result->mode;
  const bool isUsing =
      mode == VariableMode::Using || mode == VariableMode::AwaitUsing;

  ExpressionScope scope(*this, IsLexical(mode)
                                   ? ExpressionScope::Kind::LexicalDeclaration
                                   : ExpressionScope::Kind::VarDeclaration);
  scope.mode = mode;
  scope.names = names;

  const int32_t bindingsBegin = peekPosition();
  do {
    const int32_t begin = peekPosition();
    bool isPattern = false;
    if (peekAnyIdentifier()) {
      Name* name = parseAndClassifyIdentifier(next());
      if (isStrict() && isEvalOrArguments(name)) {
        report(Message::StrictEvalArguments);
        return;
      }
      declareIdentifier(name, begin);
    } else if (!isUsing) {
      isPattern = true;
      parseBindingPattern();
    } else {
      reportAt(scanner_.peekLocation(), Message::DeclarationMissingInitializer,
               nullptr, "using");
      return;
    }

    Location location = scanner_.location();
    if (check(Token::Assign)) {
      {
        AutoRestore acceptIn(acceptIn_, !isForStatement);
        parseAssignmentExpression();
      }
      location.end = endPosition();
      if (!result->firstInitializer.isValid()) {
        result->firstInitializer = location;
      }
    } else if (!isForStatement || !peekInOrOf()) {
      if (isPattern || mode == VariableMode::Const || isUsing) {
        reportAt(Location(begin, endPosition()),
                 Message::DeclarationMissingInitializer, nullptr,
                 isPattern                           ? "destructuring"
                 : mode == VariableMode::Const       ? "const"
                 : mode == VariableMode::AwaitUsing ? "await using"
                                                     : "using");
        return;
      }
    }
    if (result->count++ == 0) {
      result->firstIsIdentifier = !isPattern;
    }
  } while (check(Token::Comma));
  result->bindings = Location(bindingsBegin, endPosition());
}

Statement Parser::parseExpressionOrLabelledStatement(
    NameList* labels, NameList* ownLabels, bool allowsLabelledFunction) {
  switch (peek()) {
    case Token::Class:
      reportUnexpectedToken(next());
      return Statement::Null;
    case Token::Let: {
      const Token token = peekAhead();
      // `let` followed by these is no expression, except that a line terminator
      // can end the statement before the latter two.
      if (token != Token::LeftBracket &&
          ((token != Token::LeftBrace && token != Token::Identifier) ||
           scanner_.hasLineTerminatorAfterNext())) {
        break;
      }
      reportAt(scanner_.peekLocation(), Message::UnexpectedLexicalDeclaration);
      return Statement::Null;
    }
    default:
      break;
  }

  const bool startsWithIdentifier = peekAnyIdentifier();
  Expression expression;
  {
    ExpressionScope scope(*this, ExpressionScope::Kind::Expression);
    AutoRestore acceptIn(acceptIn_, true);
    expression = parseExpressionCoverGrammar();
    scope.validate(ExpressionScope::ExpressionError);

    if (peek() == Token::Colon && startsWithIdentifier &&
        expression.isIdentifier()) {
      declareLabel(&labels, &ownLabels, expression.name);
      next();
      if (peek() == Token::Function && !isStrict() && allowsLabelledFunction) {
        return parseFunctionDeclaration();
      }
      return parseStatement(labels, ownLabels, allowsLabelledFunction);
    }
  }
  expectSemicolon();
  if (expression.isFailure()) {
    return Statement::Null;
  }
  return expression.kind == ExpressionKind::String ? Statement::String
                                                   : Statement::Other;
}

Statement Parser::parseFunctionDeclaration() {
  next();
  const int32_t begin = position();
  if (check(Token::Mul)) {
    report(Message::GeneratorInSingleStatementContext);
    return Statement::Null;
  }
  return parseHoistableDeclaration(begin, false, false, nullptr, false);
}

// The variable that a default export without a name declares. Two of them are
// an error in which V8 shows this.
static constexpr char16_t DefaultExportName[] = u".default";

Statement Parser::parseHoistableDeclaration(NameList* names,
                                            bool isDefaultExport) {
  next();
  const int32_t begin = position();
  const bool isGenerator = check(Token::Mul);
  return parseHoistableDeclaration(begin, false, isGenerator, names,
                                   isDefaultExport);
}

Statement Parser::parseAsyncFunctionDeclaration(NameList* names,
                                                bool isDefaultExport) {
  const int32_t begin = position();
  next();
  return parseHoistableDeclaration(begin, true, false, names, isDefaultExport);
}

Statement Parser::parseHoistableDeclaration(int32_t begin, bool isAsync,
                                            bool isGenerator, NameList* names,
                                            bool isDefaultExport) {
  CHECK_RECURSION(Statement::Null);
  if (isAsync && check(Token::Mul)) {
    isGenerator = true;
  }

  Name* name;
  NameValidity validity;
  if (peek() == Token::LeftParen) {
    if (!isDefaultExport) {
      report(Message::MissingFunctionName);
      return Statement::Null;
    }
    name = newName(mozilla::MakeStringSpan(DefaultExportName));
    validity = NameValidity::Skip;
  } else {
    validity = IsStrictReservedWord(peek()) ? NameValidity::StrictReserved
                                            : NameValidity::Unknown;
    name = parseIdentifier();
  }

  const FunctionKind kind = isAsync && isGenerator
                                ? FunctionKind::AsyncGenerator
                            : isAsync     ? FunctionKind::Async
                            : isGenerator ? FunctionKind::Generator
                                          : FunctionKind::Normal;
  parseFunctionLiteral(name, scanner_.location(), validity, kind);

  // In a block, functions are lexical.
  const bool isVar =
      scope_->isDeclarationScope && scope_->kind != Scope::Kind::Module;
  const VariableKind variableKind =
      !isStrict() && !scope_->isDeclarationScope && !isAsync && !isGenerator
          ? VariableKind::SloppyBlockFunction
          : VariableKind::Normal;
  declare(name, variableKind, isVar ? VariableMode::Var : VariableMode::Let,
          scope_, begin);
  if (names && name && !names->append(name)) {
    abort();
  }
  return Statement::Empty;
}

Statement Parser::parseClassDeclaration(NameList* names, bool isDefaultExport) {
  const int32_t begin = position();
  const bool isStrictReserved = IsStrictReservedWord(peek());
  Name* name = nullptr;
  Name* variableName;
  if (isDefaultExport &&
      (peek() == Token::Extends || peek() == Token::LeftBrace)) {
    variableName = newName(mozilla::MakeStringSpan(DefaultExportName));
  } else {
    variableName = name = parseIdentifier();
  }
  {
    ExpressionScope scope(*this, ExpressionScope::Kind::Expression);
    parseClassLiteral(name, scanner_.location(), isStrictReserved, begin);
    scope.validate(ExpressionScope::ExpressionError);
  }
  declare(variableName, VariableKind::Normal, VariableMode::Let, scope_, begin,
          endPosition());
  if (names && variableName && !names->append(variableName)) {
    abort();
  }
  return Statement::Other;
}

Statement Parser::parseIfStatement(NameList* labels) {
  next();
  expect(Token::LeftParen);
  parseExpression();
  expect(Token::RightParen);
  // Labels in the first statement are not those of the second.
  NameList* copy = nullptr;
  if (labels) {
    copy = newLabelList();
    if (copy && !copy->append(labels->begin(), labels->end())) {
      abort();
    }
  }
  parseScopedStatement(copy);
  if (check(Token::Else)) {
    parseScopedStatement(labels);
  }
  return Statement::Other;
}

Statement Parser::parseContinueStatement() {
  next();
  Name* label = nullptr;
  if (!scanner_.hasLineTerminatorBeforeNext() && !IsAutoSemicolon(peek())) {
    label = parseIdentifier();
  }
  if (!lookupContinueTarget(label)) {
    report(!label                     ? Message::NoIterationStatement
           : lookupBreakTarget(label) ? Message::IllegalContinue
                                      : Message::UnknownLabel,
           label);
    return Statement::Null;
  }
  expectSemicolon();
  return Statement::Other;
}

Statement Parser::parseBreakStatement(NameList* labels) {
  next();
  Name* label = nullptr;
  if (!scanner_.hasLineTerminatorBeforeNext() && !IsAutoSemicolon(peek())) {
    label = parseIdentifier();
  }
  if (label && containsLabel(labels, label)) {
    expectSemicolon();
    return Statement::Empty;
  }
  if (!lookupBreakTarget(label)) {
    report(label ? Message::UnknownLabel : Message::IllegalBreak, label);
    return Statement::Null;
  }
  expectSemicolon();
  return Statement::Other;
}

Statement Parser::parseReturnStatement() {
  next();
  const Location location = scanner_.location();
  switch (scope_->declarationScope()->kind) {
    case Scope::Kind::Script:
    case Scope::Kind::Eval:
    case Scope::Kind::Module:
      reportAt(location, Message::IllegalReturn);
      return Statement::Null;
    case Scope::Kind::Block:
      if (functionState_->kind == FunctionKind::ClassStaticInitializer) {
        reportAt(location, Message::IllegalReturn);
        return Statement::Null;
      }
      break;
    default:
      break;
  }
  if (!scanner_.hasLineTerminatorBeforeNext() && !IsAutoSemicolon(peek())) {
    parseExpression();
  }
  expectSemicolon();
  return Statement::Other;
}

Statement Parser::parseWithStatement(NameList* labels) {
  next();
  if (isStrict()) {
    report(Message::StrictWith);
    return Statement::Null;
  }
  expect(Token::LeftParen);
  parseExpression();
  expect(Token::RightParen);
  AutoRestore currentScope(scope_, newScope(Scope::Kind::With));
  parseStatement(labels, nullptr);
  return Statement::Other;
}

Statement Parser::parseDoWhileStatement(NameList* labels, NameList* ownLabels) {
  Target target{functionState_->targets, labels, ownLabels, true, true};
  AutoRestore targets(functionState_->targets, &target);
  next();
  CHECK_RECURSION(Statement::Null);
  parseStatement(nullptr, nullptr);
  expect(Token::While);
  expect(Token::LeftParen);
  parseExpression();
  expect(Token::RightParen);
  check(Token::Semicolon);
  return Statement::Other;
}

Statement Parser::parseWhileStatement(NameList* labels, NameList* ownLabels) {
  Target target{functionState_->targets, labels, ownLabels, true, true};
  AutoRestore targets(functionState_->targets, &target);
  next();
  expect(Token::LeftParen);
  parseExpression();
  expect(Token::RightParen);
  parseStatement(nullptr, nullptr);
  return Statement::Other;
}

Statement Parser::parseThrowStatement() {
  next();
  if (scanner_.hasLineTerminatorBeforeNext()) {
    report(Message::NewlineAfterThrow);
    return Statement::Null;
  }
  parseExpression();
  expectSemicolon();
  return Statement::Other;
}

Statement Parser::parseSwitchStatement(NameList* labels) {
  next();
  expect(Token::LeftParen);
  parseExpression();
  expect(Token::RightParen);

  AutoRestore currentScope(scope_, newScope(Scope::Kind::Block));
  scope_->isNonlinear = true;
  Target target{functionState_->targets, labels, nullptr, true, false};
  AutoRestore targets(functionState_->targets, &target);
  bool hasDefault = false;
  expect(Token::LeftBrace);
  while (peek() != Token::RightBrace) {
    if (check(Token::Case)) {
      parseExpression();
    } else {
      expect(Token::Default);
      if (hasDefault) {
        report(Message::MultipleDefaultsInSwitch);
        return Statement::Null;
      }
      hasDefault = true;
    }
    expect(Token::Colon);
    while (peek() != Token::Case && peek() != Token::Default &&
           peek() != Token::RightBrace) {
      if (parseStatementListItem() == Statement::Null) {
        return Statement::Null;
      }
    }
  }
  expect(Token::RightBrace);
  return Statement::Other;
}

Statement Parser::parseTryStatement() {
  next();
  parseBlock(nullptr);
  if (peek() != Token::Catch && peek() != Token::Finally) {
    report(Message::NoCatchOrFinally);
    return Statement::Null;
  }

  if (check(Token::Catch)) {
    if (!check(Token::LeftParen)) {
      parseBlock(nullptr);
    } else {
      AutoRestore catchScope(scope_, newScope(Scope::Kind::Catch));
      Scope* outer = scope_;
      AutoRestore patternScope(scope_, newScope(Scope::Kind::Block));
      Name* variable = nullptr;
      if (peekAnyIdentifier()) {
        variable = parseNonRestrictedIdentifier();
        if (hasError()) {
          return Statement::Null;
        }
        if (!outer->variables.putNew(variable, Variable{})) {
          abort();
        }
      } else {
        ExpressionScope destructuring(
            *this, ExpressionScope::Kind::LexicalDeclaration);
        destructuring.mode = VariableMode::Let;
        parseBindingPattern();
        if (hasError()) {
          return Statement::Null;
        }
      }
      expect(Token::RightParen);

      Scope* inner = newScope(Scope::Kind::Block);
      parseBlock(nullptr, inner);
      Name* conflict = variable ? (inner->lookup(variable) ? variable : nullptr)
                                : findDeclaredIn(scope_, inner, false);
      if (conflict) {
        reportRedeclarationIn(conflict, inner);
      }
    }
  }

  if (check(Token::Finally)) {
    parseBlock(nullptr);
  }
  return hasError() ? Statement::Null : Statement::Other;
}

Statement Parser::parseForStatement(NameList* labels, NameList* ownLabels) {
  next();
  expect(Token::LeftParen);

  Declarations declarations;
  ForMode mode = ForMode::In;
  const bool startsWithLet = peek() == Token::Let;
  const bool startsWithUsing = startsWithUsingOrAwaitUsing();
  if (peek() == Token::Const || (startsWithLet && isNextLetKeyword()) ||
      startsWithUsing) {
    AutoRestore forScope(scope_, newScope(Scope::Kind::Block));
    Scope* inner = newScope(Scope::Kind::Block);
    {
      AutoRestore currentScope(scope_, inner);
      parseVariableDeclarations(true, &declarations, nullptr);
    }
    if (checkInOrOf(&mode)) {
      if (startsWithUsing && mode == ForMode::In) {
        report(Message::InvalidUsingInForInLoop);
      }
      return parseForEachWithDeclarations(declarations, mode, labels, ownLabels,
                                          inner);
    }
    expect(Token::Semicolon);
    AutoRestore currentScope(scope_, inner);
    return parseStandardForLoop(labels, ownLabels);
  }

  if (peek() == Token::Var) {
    parseVariableDeclarations(true, &declarations, nullptr);
    if (checkInOrOf(&mode)) {
      return parseForEachWithDeclarations(declarations, mode, labels, ownLabels,
                                          scope_);
    }
  } else if (peek() != Token::Semicolon) {
    const Location nextLocation = scanner_.peekLocation();
    bool isForEach;
    {
      ExpressionScope scope(*this, ExpressionScope::Kind::Expression);
      AutoRestore acceptIn(acceptIn_, false);
      Expression expression = parseExpressionCoverGrammar();
      const bool isAsync = expression.isIdentifier() &&
                           scanner_.current().token == Token::Async;
      const Location location(nextLocation.begin, endPosition());
      isForEach = checkInOrOf(&mode);
      if (isForEach) {
        if ((startsWithLet || isAsync) && mode == ForMode::Of) {
          reportAt(nextLocation,
                   startsWithLet ? Message::ForOfLet : Message::ForOfAsync);
          return Statement::Null;
        }
        if (expression.isPattern()) {
          scope.validate(ExpressionScope::PatternError);
          if (expression.isParenthesized) {
            reportAt(location, Message::InvalidDestructuringTarget);
          }
        } else if (!isAssignableIdentifier(expression)) {
          scope.validate(ExpressionScope::ExpressionError);
          if (!expression.isProperty()) {
            rewriteInvalidReference(expression, location,
                                    Message::InvalidLhsInFor, false);
          }
        }
      } else {
        scope.validate(ExpressionScope::ExpressionError);
      }
    }
    if (isForEach) {
      return parseForEachWithoutDeclarations(mode, labels, ownLabels);
    }
  }

  expect(Token::Semicolon);
  parseStandardForLoop(labels, ownLabels);
  return hasError() ? Statement::Null : Statement::Other;
}

Statement Parser::parseForEachWithDeclarations(const Declarations& declarations,
                                               ForMode mode, NameList* labels,
                                               NameList* ownLabels,
                                               Scope* inner) {
  const char* modeName = mode == ForMode::In ? "for-in" : "for-of";
  if (declarations.count != 1) {
    reportAt(declarations.bindings, Message::ForInOfLoopMultiBindings, nullptr,
             modeName);
    return Statement::Null;
  }
  if (declarations.firstInitializer.isValid() &&
      (isStrict() || mode == ForMode::Of || IsLexical(declarations.mode) ||
       !declarations.firstIsIdentifier)) {
    reportAt(declarations.firstInitializer, Message::ForInOfLoopInitializer,
             nullptr, modeName);
    return Statement::Null;
  }

  Target target{functionState_->targets, labels, ownLabels, true, true};
  AutoRestore targets(functionState_->targets, &target);
  {
    AutoRestore currentScope(scope_, newScope(Scope::Kind::Block));
    if (mode == ForMode::Of) {
      parseAssignmentExpression();
    } else {
      parseExpression();
    }
  }
  expect(Token::RightParen);
  AutoRestore currentScope(scope_, inner);
  parseStatement(nullptr, nullptr);
  return Statement::Other;
}

Statement Parser::parseForEachWithoutDeclarations(ForMode mode,
                                                  NameList* labels,
                                                  NameList* ownLabels) {
  Target target{functionState_->targets, labels, ownLabels, true, true};
  AutoRestore targets(functionState_->targets, &target);
  if (mode == ForMode::Of) {
    parseAssignmentExpression();
  } else {
    parseExpression();
  }
  expect(Token::RightParen);
  parseStatement(nullptr, nullptr);
  return hasError() ? Statement::Null : Statement::Other;
}

Statement Parser::parseStandardForLoop(NameList* labels, NameList* ownLabels) {
  CHECK_RECURSION(Statement::Null);
  Target target{functionState_->targets, labels, ownLabels, true, true};
  AutoRestore targets(functionState_->targets, &target);
  if (peek() != Token::Semicolon) {
    parseExpression();
  }
  expect(Token::Semicolon);
  if (peek() != Token::RightParen) {
    parseExpression();
  }
  expect(Token::RightParen);
  parseStatement(nullptr, nullptr);
  return hasError() ? Statement::Null : Statement::Other;
}

Statement Parser::parseForAwaitStatement(NameList* labels,
                                         NameList* ownLabels) {
  AutoRestore forScope(scope_, newScope(Scope::Kind::Block));
  expect(Token::For);
  expect(Token::Await);
  if (scanner_.current().containsEscapes()) {
    reportUnexpectedToken(Token::EscapedKeyword);
    return Statement::Null;
  }
  expect(Token::LeftParen);

  Target target{functionState_->targets, labels, ownLabels, true, true};
  AutoRestore targets(functionState_->targets, &target);
  Scope* inner = newScope(Scope::Kind::Block);
  const bool startsWithLet = peek() == Token::Let;
  if (peek() == Token::Var || peek() == Token::Const ||
      (startsWithLet && isNextLetKeyword()) || startsWithUsingOrAwaitUsing()) {
    Declarations declarations;
    {
      AutoRestore currentScope(scope_, inner);
      parseVariableDeclarations(true, &declarations, nullptr);
    }
    if (declarations.count != 1) {
      reportAt(declarations.bindings, Message::ForInOfLoopMultiBindings,
               nullptr, "for-await-of");
      return Statement::Null;
    }
    if (declarations.firstInitializer.isValid()) {
      reportAt(declarations.firstInitializer, Message::ForInOfLoopInitializer,
               nullptr, "for-await-of");
      return Statement::Null;
    }
  } else {
    if (startsWithLet) {
      reportAt(scanner_.peekLocation(), Message::ForOfLet);
      return Statement::Null;
    }
    const int32_t begin = peekPosition();
    AutoRestore currentScope(scope_, inner);
    ExpressionScope scope(*this, ExpressionScope::Kind::Expression);
    Expression left = parseLeftHandSideExpression();
    const Location location(begin, endPosition());
    if (left.isPattern()) {
      scope.validate(ExpressionScope::PatternError);
      if (left.isParenthesized) {
        reportAt(location, Message::InvalidDestructuringTarget);
      }
    } else if (!isAssignableIdentifier(left)) {
      scope.validate(ExpressionScope::ExpressionError);
      if (!left.isProperty()) {
        rewriteInvalidReference(left, location, Message::InvalidLhsInFor,
                                false);
      }
    }
  }

  expect(Token::Of);
  {
    AutoRestore currentScope(scope_, newScope(Scope::Kind::Block));
    parseAssignmentExpression();
  }
  expect(Token::RightParen);
  AutoRestore currentScope(scope_, inner);
  parseStatement(nullptr, nullptr);
  return Statement::Other;
}

// -----------------------------------------------------------------------------
// Modules.

Statement Parser::parseModuleItem() {
  if (peek() == Token::Export) {
    return parseExportDeclaration();
  }
  if (peek() == Token::Import && peekAhead() != Token::LeftParen &&
      peekAhead() != Token::Period) {
    parseImportDeclaration();
    return Statement::Empty;
  }
  return parseStatementListItem();
}

Name* Parser::parseExportSpecifierName() {
  const Token token = next();
  if (IsPropertyName(token)) {
    return currentName();
  }
  if (token == Token::String) {
    const Characters& name = scanner_.current().literal;
    for (size_t i = 0; i < name.length(); i++) {
      if (!unicode::IsSurrogate(name[i])) {
        continue;
      }
      if (!unicode::IsLeadSurrogate(name[i]) || i + 1 == name.length() ||
          !unicode::IsTrailSurrogate(name[i + 1])) {
        report(Message::InvalidModuleExportName);
        return nullptr;
      }
      i++;
    }
    return currentName();
  }
  reportUnexpectedToken(token);
  return nullptr;
}

void Parser::parseImportAttributes() {
  if (!check(Token::With)) {
    return;
  }
  expect(Token::LeftBrace);
  NameList keys;
  while (peek() != Token::RightBrace) {
    Name* key = check(Token::String) ? currentName() : parsePropertyName();
    Location location = scanner_.location();
    expect(Token::Colon);
    expect(Token::String);
    location.end = endPosition();
    if (containsLabel(&keys, key)) {
      reportAt(location, Message::ImportAttributesDuplicateKey, key);
      break;
    }
    if (!keys.append(key)) {
      abort();
    }
    if (peek() == Token::RightBrace) {
      break;
    }
    if (!check(Token::Comma)) {
      reportUnexpectedToken(next());
      break;
    }
  }
  expect(Token::RightBrace);
}

void Parser::parseNamedImports() {
  expect(Token::LeftBrace);
  while (peek() != Token::RightBrace) {
    Name* name = parseExportSpecifierName();
    if (checkContextualKeyword("as")) {
      name = parsePropertyName();
    }
    if (!IsValidIdentifier(scanner_.current().token, true, false, true)) {
      report(Message::UnexpectedReserved);
      return;
    }
    if (isEvalOrArguments(name)) {
      report(Message::StrictEvalArguments);
      return;
    }
    declare(name, VariableKind::Normal, VariableMode::Const, scope_, position(),
            endPosition());
    if (peek() == Token::RightBrace) {
      break;
    }
    expect(Token::Comma);
  }
  expect(Token::RightBrace);
}

void Parser::parseImportDeclaration() {
  const int32_t begin = peekPosition();
  next();
  if (check(Token::String)) {
    parseImportAttributes();
    expectSemicolon();
    return;
  }
  bool hasDefault = false;
  if (peek() != Token::Mul && peek() != Token::LeftBrace) {
    hasDefault = true;
    Name* name = parseNonRestrictedIdentifier();
    declare(name, VariableKind::Normal, VariableMode::Const, scope_, begin,
            endPosition());
  }
  if (!hasDefault || check(Token::Comma)) {
    if (check(Token::Mul)) {
      expectContextualKeyword("as");
      Name* name = parseNonRestrictedIdentifier();
      declare(name, VariableKind::Normal, VariableMode::Const, scope_, begin,
              endPosition());
    } else if (peek() == Token::LeftBrace) {
      parseNamedImports();
    } else {
      reportUnexpectedToken(scanner_.current().token);
      return;
    }
  }
  expectContextualKeyword("from");
  expect(Token::String);
  parseImportAttributes();
  expectSemicolon();
}

void Parser::addExport(Name* exportName, Name* localName, Location location,
                       bool isIndirect) {
  if (!exports_.append(
          ModuleExport{exportName, localName, location, isIndirect})) {
    abort();
  }
}

Statement Parser::parseExportDefault() {
  next();
  const Location location = scanner_.location();
  NameList names;
  Statement result = Statement::Other;
  if (peek() == Token::Function) {
    result = parseHoistableDeclaration(&names, true);
  } else if (peek() == Token::Class) {
    next();
    result = parseClassDeclaration(&names, true);
  } else if (peek() == Token::Async && peekAhead() == Token::Function &&
             !scanner_.hasLineTerminatorAfterNext()) {
    next();
    result = parseAsyncFunctionDeclaration(&names, true);
  } else {
    const int32_t begin = position();
    parseAssignmentExpression();
    declare(newName(mozilla::MakeStringSpan(DefaultExportName)),
            VariableKind::Normal, VariableMode::Const, scope_, begin,
            endPosition());
    expectSemicolon();
  }
  static constexpr char16_t DefaultName[] = u"default";
  addExport(newName(mozilla::MakeStringSpan(DefaultName)), nullptr, location,
            true);
  return result;
}

void Parser::parseExportStar() {
  next();
  if (checkContextualKeyword("as")) {
    Name* name = parseExportSpecifierName();
    addExport(name, nullptr, scanner_.location(), true);
  }
  expectContextualKeyword("from");
  expect(Token::String);
  parseImportAttributes();
  expectSemicolon();
}

Statement Parser::parseExportDeclaration() {
  next();
  NameList names;
  Location location = scanner_.peekLocation();
  Statement result = Statement::Other;
  switch (peek()) {
    case Token::Default:
      return parseExportDefault();
    case Token::Mul:
      parseExportStar();
      return Statement::Empty;
    case Token::LeftBrace: {
      Location reserved;
      Location stringName;
      Vector<ModuleExport, 8, SystemAllocPolicy> specifiers;
      next();
      while (peek() != Token::RightBrace) {
        const Token token = peek();
        Name* localName = parseExportSpecifierName();
        if (!stringName.isValid() && token == Token::String) {
          stringName = scanner_.location();
        } else if (!reserved.isValid() &&
                   !IsValidIdentifier(token, true, false, true)) {
          reserved = scanner_.location();
        }
        Name* exportName = localName;
        Location specifier = scanner_.location();
        if (checkContextualKeyword("as")) {
          exportName = parseExportSpecifierName();
          specifier.end = endPosition();
        }
        if (!specifiers.append(
                ModuleExport{exportName, localName, specifier, false})) {
          abort();
        }
        if (peek() == Token::RightBrace) {
          break;
        }
        if (!check(Token::Comma)) {
          reportUnexpectedToken(next());
          break;
        }
      }
      expect(Token::RightBrace);

      const bool isIndirect = checkContextualKeyword("from");
      if (isIndirect) {
        expect(Token::String);
        parseImportAttributes();
      } else if (reserved.isValid()) {
        reportAt(reserved, Message::UnexpectedReserved);
        return Statement::Null;
      } else if (stringName.isValid()) {
        reportAt(stringName, Message::ModuleExportNameWithoutFromClause);
        return Statement::Null;
      }
      expectSemicolon();
      for (const ModuleExport& specifier : specifiers) {
        addExport(specifier.exportName, specifier.localName, specifier.location,
                  isIndirect);
      }
      return Statement::Empty;
    }
    case Token::Function:
      result = parseHoistableDeclaration(&names, false);
      break;
    case Token::Class:
      next();
      result = parseClassDeclaration(&names, false);
      break;
    case Token::Var:
    case Token::Let:
    case Token::Const:
      result = parseVariableStatement(&names);
      break;
    case Token::Async:
      next();
      if (peek() == Token::Function &&
          !scanner_.hasLineTerminatorBeforeNext()) {
        result = parseAsyncFunctionDeclaration(&names, false);
        break;
      }
      [[fallthrough]];
    default:
      reportUnexpectedToken(scanner_.current().token);
      return Statement::Null;
  }
  location.end = endPosition();
  for (Name* name : names) {
    addExport(name, name, location, false);
  }
  return result;
}

void Parser::validateExports() {
  // The last one that isn't the first of its name.
  const ModuleExport* duplicate = nullptr;
  for (size_t i = 0; i < exports_.length(); i++) {
    for (size_t j = 0; j < i; j++) {
      if (exports_[i].exportName == exports_[j].exportName &&
          (!duplicate ||
           exports_[i].location.begin > duplicate->location.begin)) {
        duplicate = &exports_[i];
        break;
      }
    }
  }
  if (duplicate) {
    reportAt(duplicate->location, Message::DuplicateExport,
             duplicate->exportName);
    return;
  }
  for (const ModuleExport& entry : exports_) {
    if (!entry.isIndirect && entry.localName &&
        !scope_->lookup(entry.localName)) {
      reportAt(entry.location, Message::ModuleExportUndefined, entry.localName);
      return;
    }
  }
}

// -----------------------------------------------------------------------------
// Programs.

bool Parser::parse(ChromiumSyntaxError* error) {
  Scope* scope = newScope(Scope::Kind::Script, true);
  if (!scope) {
    return false;
  }
  AutoRestore programScope(scope_, scope);
  if (isModule()) {
    scope = newScope(Scope::Kind::Module, true, FunctionKind::Module);
    scope->isStrict = true;
  } else if (program_.kind == ChromiumProgram::Kind::Eval ||
             program_.kind == ChromiumProgram::Kind::FunctionEval) {
    scope = newScope(Scope::Kind::Eval, true);
  }
  scope->isStrict |= program_.isStrict;
  AutoRestore currentScope(scope_, scope);
  FunctionState state{nullptr, scope, scope->functionKind};
  AutoRestore functionState(functionState_, &state);

  if (isModule()) {
    while (peek() != Token::Eos) {
      if (parseModuleItem() == Statement::Null) {
        break;
      }
    }
    if (!hasError()) {
      validateExports();
    }
  } else if (program_.kind == ChromiumProgram::Kind::FunctionBody) {
    expect(Token::Function);
    if (peek() != Token::LeftParen) {
      next();
    }
    isParsingFunctionBody_ = true;
    parseFunctionLiteral(nullptr, Location(0, 0), NameValidity::Skip,
                         FunctionKind::Normal);
  } else {
    parseStatementList(Token::Eos);
  }
  if (isStrict()) {
    checkStrictOctal(0, endPosition());
  }
  checkConflictingVars(scope);

  if (isAborted_ || scanner_.ranOutOfMemory() || message_ == Message::None) {
    return false;
  }
  error->begin = std::max(location_.begin, 0);
  error->end = std::max(location_.end, 0);
  if (scanner_.sourceURL().length()) {
    error->sourceURL = EncodeChromiumMessage(scanner_.sourceURL());
  }

  // The operand, in UTF-8.
  Vector<char, 128, SystemAllocPolicy> text;
  for (const char* p = MessageTexts[size_t(message_)]; *p; p++) {
    if (*p != '%') {
      if (!text.append(*p)) {
        return false;
      }
      continue;
    }
    if (textArgument_) {
      if (!text.append(textArgument_, strlen(textArgument_))) {
        return false;
      }
    } else if (nameArgument_) {
      for (size_t i = 0; i < nameArgument_->length; i++) {
        char32_t ch = nameArgument_->chars[i];
        if (unicode::IsLeadSurrogate(ch) && i + 1 < nameArgument_->length &&
            unicode::IsTrailSurrogate(nameArgument_->chars[i + 1])) {
          ch = unicode::UTF16Decode(ch, nameArgument_->chars[++i]);
        }
        char bytes[4];
        size_t count = 0;
        if (ch < 0x80) {
          bytes[count++] = char(ch);
        } else {
          if (ch < 0x800) {
            bytes[count++] = char(0xC0 | (ch >> 6));
          } else {
            if (ch < 0x10000) {
              bytes[count++] = char(0xE0 | (ch >> 12));
            } else {
              bytes[count++] = char(0xF0 | (ch >> 18));
              bytes[count++] = char(0x80 | ((ch >> 12) & 0x3F));
            }
            bytes[count++] = char(0x80 | ((ch >> 6) & 0x3F));
          }
          bytes[count++] = char(0x80 | (ch & 0x3F));
        }
        if (!text.append(bytes, count)) {
          return false;
        }
      }
    }
  }
  if (!text.append('\0')) {
    return false;
  }
  error->message.reset(text.extractOrCopyRawBuffer());
  return bool(error->message);
}

}  // namespace

}  // namespace js::frontend::chromium

bool js::frontend::FindChromiumSyntaxError(
    FrontendContext* fc, mozilla::Span<const char16_t> source,
    const ChromiumProgram& program, ChromiumSyntaxError* error) {
  // Positions are signed.
  if (source.size() >= size_t(INT32_MAX) - 16) {
    return false;
  }
  chromium::Parser parser(fc, source, program);
  return parser.parse(error);
}
