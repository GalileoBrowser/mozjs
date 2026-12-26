/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * vim: set ts=8 sts=2 et sw=2 tw=80:
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "vm/ChromiumErrors.h"

#include <string.h>

#include "js/CharacterEncoding.h"
#include "js/friend/ErrorMessages.h"  // js::GetErrorMessage, JSMSG_*
#include "js/Printf.h"                // JS_smprintf
#include "js/Vector.h"
#include "util/Text.h"
#include "util/Unicode.h"
#include "vm/ChromiumCallSite.h"
#include "vm/FrameIter.h"
#include "vm/GlobalObject.h"
#include "vm/JSContext.h"
#include "vm/JSFunction.h"
#include "vm/NativeObject.h"
#include "vm/Realm.h"
#include "vm/Scope.h"
#include "vm/StringType.h"
#include "vm/SymbolType.h"

#include "vm/FrameIter-inl.h"  // js::FrameIter::unaliasedForEachActual
#include "vm/JSContext-inl.h"
#include "vm/JSFunction-inl.h"  // js::GetFunctionNameBytes
#include "vm/NativeObject-inl.h"
#include "vm/BytecodeUtil.h"
#include "vm/JSObject.h"

using namespace js;

using JS::UniqueChars;

bool js::UsesChromiumErrors(JSContext* cx) {
  return cx->realm() && cx->realm()->creationOptions().chromiumProfile();
}

bool js::ReportChromiumError(JSContext* cx, JSExnType type, const char* text,
                             std::initializer_list<const char*> arguments) {
  Vector<char, 128, SystemAllocPolicy> message;
  auto argument = arguments.begin();
  for (; *text; text++) {
    bool ok;
    if (*text == '%') {
      MOZ_ASSERT(argument != arguments.end());
      if (!*argument) {
        return false;
      }
      ok = message.append(*argument, strlen(*argument));
      argument++;
    } else {
      ok = message.append(*text);
    }
    if (!ok) {
      ReportOutOfMemory(cx);
      return false;
    }
  }
  MOZ_ASSERT(argument == arguments.end());
  if (!message.append('\0')) {
    ReportOutOfMemory(cx);
    return false;
  }

  unsigned number;
  switch (type) {
    case JSEXN_RANGEERR:
      number = JSMSG_CHROMIUM_RANGE_ERROR;
      break;
    case JSEXN_REFERENCEERR:
      number = JSMSG_CHROMIUM_REFERENCE_ERROR;
      break;
    case JSEXN_SYNTAXERR:
      number = JSMSG_CHROMIUM_SYNTAX_ERROR;
      break;
    case JSEXN_WASMCOMPILEERROR:
      number = JSMSG_WASM_COMPILE_ERROR;
      break;
    case JSEXN_WASMLINKERROR:
      number = JSMSG_CHROMIUM_LINK_ERROR;
      break;
    case JSEXN_WASMRUNTIMEERROR:
      number = JSMSG_CHROMIUM_RUNTIME_ERROR;
      break;
#ifdef ENABLE_WASM_JSPI
    case JSEXN_WASMSUSPENDERROR:
      number = JSMSG_CHROMIUM_SUSPEND_ERROR;
      break;
#endif
    default:
      MOZ_ASSERT(type == JSEXN_TYPEERR);
      number = JSMSG_CHROMIUM_TYPE_ERROR;
      break;
  }
  JS_ReportErrorNumberUTF8(cx, GetErrorMessage, nullptr, number,
                           message.begin());
  return false;
}

template <typename CharT>
UniqueChars js::EncodeChromiumMessage(mozilla::Range<const CharT> chars) {
  Vector<char, 128, SystemAllocPolicy> bytes;
  const size_t length = chars.length();
  for (size_t i = 0; i < length; i++) {
    char32_t ch = chars[i];
    if (unicode::IsLeadSurrogate(ch) && i + 1 < length &&
        unicode::IsTrailSurrogate(chars[i + 1])) {
      ch = unicode::UTF16Decode(ch, chars[++i]);
    }
    bool ok;
    if (ch && ch < 0x80) {
      ok = bytes.append(char(ch));
    } else if (ch < 0x800) {
      ok = bytes.append(char(0xC0 | (ch >> 6))) &&
           bytes.append(char(0x80 | (ch & 0x3F)));
    } else if (ch < 0x10000) {
      ok = bytes.append(char(0xE0 | (ch >> 12))) &&
           bytes.append(char(0x80 | ((ch >> 6) & 0x3F))) &&
           bytes.append(char(0x80 | (ch & 0x3F)));
    } else {
      ok = bytes.append(char(0xF0 | (ch >> 18))) &&
           bytes.append(char(0x80 | ((ch >> 12) & 0x3F))) &&
           bytes.append(char(0x80 | ((ch >> 6) & 0x3F))) &&
           bytes.append(char(0x80 | (ch & 0x3F)));
    }
    if (!ok) {
      return nullptr;
    }
  }
  if (!bytes.append('\0')) {
    return nullptr;
  }
  return UniqueChars(bytes.extractOrCopyRawBuffer());
}

template UniqueChars js::EncodeChromiumMessage(
    mozilla::Range<const Latin1Char> chars);
template UniqueChars js::EncodeChromiumMessage(
    mozilla::Range<const char16_t> chars);

UniqueChars js::EncodeChromiumMessage(JSContext* cx, JSString* string) {
  JSLinearString* linear = string->ensureLinear(cx);
  if (!linear) {
    return nullptr;
  }
  UniqueChars chars;
  {
    JS::AutoCheckCannotGC nogc;
    chars = linear->hasLatin1Chars()
                ? EncodeChromiumMessage(linear->latin1Range(nogc))
                : EncodeChromiumMessage(linear->twoByteRange(nogc));
  }
  if (!chars) {
    ReportOutOfMemory(cx);
  }
  return chars;
}

UniqueChars js::EncodeErrorArgument(JSContext* cx, JSString* string) {
  return UsesChromiumErrors(cx) ? EncodeChromiumMessage(cx, string)
                                : StringToNewUTF8CharsZ(cx, *string);
}

bool js::DecodeChromiumMessage(JSContext* cx, const char* message,
                               MutableHandleString result) {
  auto* bytes = reinterpret_cast<const unsigned char*>(message);
  bool isEncoded = false;
  for (const auto* p = bytes; *p && !isEncoded; p++) {
    // Neither is in a UTF-8 string.
    isEncoded = *p == 0xC0 || (*p == 0xED && p[1] >= 0xA0);
  }
  if (!isEncoded) {
    return true;
  }

  Vector<char16_t, 128> chars(cx);
  auto next = [&]() { return char32_t(*bytes ? *bytes++ & 0x3F : 0); };
  while (*bytes) {
    char32_t ch = *bytes++;
    if (ch >= 0xF0) {
      ch = (ch & 0x07) << 18;
      ch |= next() << 12;
      ch |= next() << 6;
      ch |= next();
    } else if (ch >= 0xE0) {
      ch = (ch & 0x0F) << 12;
      ch |= next() << 6;
      ch |= next();
    } else if (ch >= 0xC0) {
      ch = (ch & 0x1F) << 6;
      ch |= next();
    }
    if (ch >= 0x10000 ? !chars.append(unicode::LeadSurrogate(ch)) ||
                            !chars.append(unicode::TrailSurrogate(ch))
                      : !chars.append(char16_t(ch))) {
      return false;
    }
  }
  result.set(NewStringCopyN<CanGC>(cx, chars.begin(), chars.length()));
  return result;
}

bool js::ReportChromiumValueError(JSContext* cx, JSExnType type,
                                  const char* text, HandleValue value) {
  UniqueChars description = ChromiumReceiverDescription(cx, value);
  return ReportChromiumError(cx, type, text, {description.get()});
}

UniqueChars js::ChromiumKeyDescription(JSContext* cx, HandleId id) {
  RootedValue key(cx, IdToValue(id));
  // Runs no script: a key is a string, an index or a symbol.
  return ChromiumReceiverDescription(cx, key);
}

// -----------------------------------------------------------------------------
// Names of builtin functions.

static bool IsOneOf(const char* name, std::initializer_list<const char*> names) {
  for (const char* other : names) {
    if (strcmp(name, other) == 0) {
      return true;
    }
  }
  return false;
}

namespace {

struct Builtin {
  // The class of the prototype or constructor that has the function, in V8's
  // spelling.
  const char* owner = nullptr;
  bool isStatic = false;
};

}  // namespace

static bool HoldsFunction(JSObject* object, JSFunction* function) {
  if (!object || !object->is<NativeObject>()) {
    return false;
  }
  NativeObject* native = &object->as<NativeObject>();
  for (ShapePropertyIter<NoGC> iter(native->shape()); !iter.done(); iter++) {
    if (iter->isDataProperty()) {
      const Value& value = native->getSlot(iter->slot());
      if (value.isObject() && &value.toObject() == function) {
        return true;
      }
    } else if (iter->isAccessorProperty() &&
               (native->getGetter(*iter) == function ||
                native->getSetter(*iter) == function)) {
      return true;
    }
  }
  return false;
}

static const char* OwnerName(JSProtoKey key) {
  switch (key) {
    case JSProto_TypedArray:
      return "TypedArray";
    case JSProto_Collator:
      return "Intl.Collator";
    case JSProto_DateTimeFormat:
      return "Intl.DateTimeFormat";
    case JSProto_DisplayNames:
      return "Intl.DisplayNames";
    case JSProto_ListFormat:
      return "Intl.ListFormat";
    case JSProto_Locale:
      return "Intl.Locale";
    case JSProto_NumberFormat:
      return "Intl.NumberFormat";
    case JSProto_PluralRules:
      return "Intl.PluralRules";
    case JSProto_RelativeTimeFormat:
      return "Intl.RelativeTimeFormat";
    case JSProto_Segmenter:
      return "Intl.Segmenter";
    default:
      return ProtoKeyToClass(key) ? ProtoKeyToClass(key)->name : nullptr;
  }
}

// Find what holds |function|. Only what the global's standard prototypes and
// constructors already have is examined.
static bool FindBuiltin(JSContext* cx, JSFunction* function, Builtin* builtin) {
  GlobalObject* global = cx->global();

  using ProtoKind = GlobalObjectData::ProtoKind;
  static constexpr struct {
    ProtoKind kind;
    const char* name;
  } iterators[] = {
      {ProtoKind::ArrayIteratorProto, "Array Iterator"},
      {ProtoKind::StringIteratorProto, "String Iterator"},
      {ProtoKind::RegExpStringIteratorProto, "%RegExpStringIterator%"},
      {ProtoKind::GeneratorObjectProto, "[Generator]"},
      {ProtoKind::AsyncGeneratorProto, "[AsyncGenerator]"},
      {ProtoKind::MapIteratorProto, "Map Iterator"},
      {ProtoKind::SetIteratorProto, "Set Iterator"},
      {ProtoKind::IteratorHelperProto, "Iterator Helper"},
      {ProtoKind::WrapForValidIteratorProto, "%WrapForValidIteratorPrototype%"},
      {ProtoKind::SegmentsProto, "%Segments%"},
      {ProtoKind::SegmentIteratorProto, "%SegmentIterator%"},
  };
  for (const auto& iterator : iterators) {
    if (HoldsFunction(global->maybeBuiltinProto(iterator.kind), function)) {
      builtin->owner = iterator.name;
      return true;
    }
  }

  for (size_t index = 1; index < JSProto_LIMIT; index++) {
    JSProtoKey key = JSProtoKey(index);
    const bool onPrototype =
        HoldsFunction(global->maybeGetPrototype(key), function);
    if (onPrototype ||
        HoldsFunction(global->maybeGetConstructor(key), function)) {
      builtin->owner = OwnerName(key);
      builtin->isStatic = !onPrototype;
      return builtin->owner;
    }
  }
  return false;
}

// V8's name for Temporal's getter |name|.
static const char* TemporalGetterName(const char* owner, const char* name) {
  if (strcmp(name, "yearOfWeek") == 0) {
    return "YearOfWeek";
  }
  if (strcmp(owner, "Temporal.ZonedDateTime") == 0) {
    if (strcmp(name, "epochNanoseconds") == 0) {
      return "nanoseconds";
    }
    if (strcmp(name, "timeZoneId") == 0) {
      return "time_zone";
    }
  }
  return name;
}

// What V8 has in front of the name of the accessor function |name|. Only
// Temporal's are without it.
static const char* AccessorPrefix(const char* owner, const char* name) {
  static constexpr char Temporal[] = "Temporal.";
  if (strncmp(owner, Temporal, strlen(Temporal)) == 0) {
    return "";
  }
  return name[0] == 'g' ? "get " : "set ";
}

bool js::IsChromiumBuiltin(JSContext* cx, JSFunction* callee) {
  Builtin builtin;
  return FindBuiltin(cx, callee, &builtin);
}

static thread_local const AutoChromiumBuiltin* sRunningBuiltin = nullptr;

js::AutoChromiumBuiltin::AutoChromiumBuiltin(JSContext* cx,
                                             const CallArgs& args)
    : previous_(sRunningBuiltin), callee_(cx, &args.callee()) {
  sRunningBuiltin = this;
}

const AutoChromiumBuiltin* js::AutoChromiumBuiltin::current() {
  return sRunningBuiltin;
}

js::AutoChromiumBuiltin::~AutoChromiumBuiltin() { sRunningBuiltin = previous_; }

// The self-hosted builtin function that runs, past the functions that implement
// it. Null if other code runs.
static JSFunction* RunningSelfHostedBuiltin(JSContext* cx, Builtin* builtin) {
  RootedFunction callee(cx);
  for (ScriptFrameIter iter(cx); !iter.done() && iter.isFunctionFrame();
       ++iter) {
    callee = iter.callee(cx);
    if (!callee->isSelfHostedOrIntrinsic()) {
      return nullptr;
    }
    if (FindBuiltin(cx, callee, builtin)) {
      return callee;
    }
  }
  return nullptr;
}

UniqueChars js::ChromiumRunningBuiltinName(JSContext* cx) {
  // Activations and AutoChromiumBuiltin are on the native stack, which grows
  // down: what is called later has the lower address.
  const AutoChromiumBuiltin* native = AutoChromiumBuiltin::current();
  Builtin builtin;
  RootedFunction callee(cx);
  if (!native || uintptr_t(cx->activation()) < uintptr_t(native)) {
    callee = RunningSelfHostedBuiltin(cx, &builtin);
  }
  if (!callee && native && native->callee()->is<JSFunction>()) {
    callee = &native->callee()->as<JSFunction>();
    if (!FindBuiltin(cx, callee, &builtin)) {
      callee = nullptr;
    }
  }
  if (!callee) {
    return DuplicateString(cx, "");
  }
  UniqueChars nameBytes;
  const char* name = GetFunctionNameBytes(cx, callee, &nameBytes);
  if (!name) {
    return nullptr;
  }
  const char* owner = builtin.owner;
  if (strcmp(owner, "TypedArray") == 0) {
    owner = "%TypedArray%";
  }
  const char* accessor = "";
  if (strncmp(name, "get ", 4) == 0 || strncmp(name, "set ", 4) == 0) {
    accessor = AccessorPrefix(owner, name);
    name += 4;
  }
  UniqueChars text =
      JS_smprintf("%s%s%s%s", accessor, owner,
                  builtin.isStatic ? "." : ".prototype.", name);
  if (!text) {
    ReportOutOfMemory(cx);
  }
  return text;
}

bool js::ReportChromiumDetachedBuffer(JSContext* cx) {
  UniqueChars name = ChromiumRunningBuiltinName(cx);
  if (!name) {
    return false;
  }
  if (!name[0]) {
    // Not a call of one of these builtins. V8 has no such error.
    JS_ReportErrorNumberASCII(cx, GetErrorMessage, nullptr,
                              JSMSG_TYPED_ARRAY_DETACHED);
    return false;
  }

  // Not every name is that of the function that was called.
  const char* called = name.get();
  if (IsOneOf(called, {"%TypedArray%.prototype.keys",
                       "%TypedArray%.prototype.reduce"}) ||
      strncmp(called, "ArrayBuffer.", 12) == 0) {
    return ReportChromiumError(cx, JSEXN_TYPEERR,
                               "Cannot perform % on a detached ArrayBuffer",
                               {called});
  }
  if (strcmp(called, "%TypedArray%.prototype.findLastIndex") == 0) {
    called = "%TypedArray%.prototype.findIndexLast";
  } else if (strcmp(called, "%TypedArray%.from") == 0) {
    called = "%TypedArray%.prototype.values";
  } else if (strcmp(called, "Atomics.compareExchange") == 0) {
    called = "Atomics.store";
  } else if (strcmp(called, "Atomics.waitAsync") == 0) {
    called = "Atomics.wait";
  }
  return ReportChromiumError(
      cx, JSEXN_TYPEERR,
      "Cannot perform % on a detached or out-of-bounds ArrayBuffer", {called});
}

bool js::ReportChromiumNumberError(JSContext* cx, JSExnType type,
                                   const char* text, double number) {
  RootedValue value(cx, NumberValue(number));
  return ReportChromiumValueError(cx, type, text, value);
}

// -----------------------------------------------------------------------------

// Function.prototype.apply and call name the kind of what is not a function.
static const char* KindWithArticle(HandleValue value) {
  switch (value.type()) {
    case ValueType::Undefined:
      return "undefined";
    case ValueType::Null:
      return "null";
    case ValueType::Boolean:
      return "a boolean";
    case ValueType::String:
      return "a string";
    case ValueType::Symbol:
      return "a symbol";
    case ValueType::BigInt:
      return "a bigint";
    case ValueType::Double:
    case ValueType::Int32:
      return "a number";
    default:
      return "an object";
  }
}

void js::ReportChromiumApplyNonFunction(JSContext* cx, HandleValue target) {
  UniqueChars value = ChromiumReceiverDescription(cx, target);
  ReportChromiumError(
      cx, JSEXN_TYPEERR,
      "Function.prototype.apply was called on %, which is % and not a function",
      {value.get(), KindWithArticle(target)});
}

bool js::ReportChromiumIncompatibleReceiver(JSContext* cx,
                                            HandleFunction function,
                                            HandleValue receiver,
                                            const char* fallbackOwner) {
  RootedFunction callee(cx, function);
  if (callee->isIntrinsic()) {
    // Self-hosted code called it to look at a wrapper.
    for (ScriptFrameIter iter(cx);
         !iter.done() && iter.isFunctionFrame() &&
         iter.callee(cx)->isSelfHostedOrIntrinsic();
         ++iter) {
      if (IsChromiumBuiltin(cx, iter.callee(cx))) {
        callee = iter.callee(cx);
        break;
      }
    }
  }
  UniqueChars nameBytes;
  const char* name = GetFunctionNameBytes(cx, callee, &nameBytes);
  if (!name) {
    return false;
  }
  UniqueChars value = ChromiumReceiverDescription(cx, receiver);
  if (!value) {
    return false;
  }

  Builtin builtin;
  if (!FindBuiltin(cx, callee, &builtin)) {
    if (!fallbackOwner) {
      return ReportChromiumError(
          cx, JSEXN_TYPEERR, "Method % called on incompatible receiver %",
          {name, value.get()});
    }
    builtin.owner = fallbackOwner;
  }
  const char* owner = builtin.owner;

  const char* accessor = "";
  if (strncmp(name, "get ", 4) == 0 || strncmp(name, "set ", 4) == 0) {
    accessor = AccessorPrefix(owner, name);
    name += 4;
    if (strncmp(owner, "Temporal.", strlen("Temporal.")) == 0) {
      name = TemporalGetterName(owner, name);
    }
  }
  // [Symbol.match] is spelled @@match.
  UniqueChars symbolName;
  if (strncmp(name, "[Symbol.", 8) == 0) {
    symbolName = DuplicateString(cx, name + 6);
    if (!symbolName) {
      return false;
    }
    symbolName[0] = symbolName[1] = '@';
    symbolName[strlen(symbolName.get()) - 1] = '\0';
  }

  if (IsOneOf(owner, {"Number", "String", "Boolean", "BigInt", "Symbol"})) {
    if (strcmp(owner, "String") == 0 &&
        !IsOneOf(name, {"toString", "valueOf"})) {
      return ReportChromiumNullStringReceiver(cx, name);
    }
    return symbolName
               ? ReportChromiumError(
                     cx, JSEXN_TYPEERR,
                     "%.prototype [ % ] requires that 'this' be a %",
                     {owner, symbolName.get(), owner})
               : ReportChromiumError(
                     cx, JSEXN_TYPEERR,
                     "%.prototype.% requires that 'this' be a %",
                     {owner, name, owner});
  }

  if (strcmp(owner, "Date") == 0) {
    if ((strncmp(name, "get", 3) == 0 && strcmp(name, "getYear") != 0) ||
        strcmp(name, "valueOf") == 0) {
      return ReportChromiumError(cx, JSEXN_TYPEERR, "this is not a Date object.");
    }
    if (symbolName) {
      return ReportChromiumError(
          cx, JSEXN_TYPEERR,
          "Method Date.prototype [ % ] called on incompatible receiver %",
          {symbolName.get(), value.get()});
    }
  }

  // Some of V8's typed array methods are written in C++ and name themselves.
  if (strcmp(owner, "TypedArray") == 0) {
    if (*accessor ? strcmp(name, "buffer") == 0
                  : IsOneOf(name, {"at", "join", "slice", "sort", "subarray",
                                   "toLocaleString", "toReversed",
                                   "toSorted"})) {
      owner = "%TypedArray%";
    } else if (!*accessor) {
      return ReportChromiumError(cx, JSEXN_TYPEERR,
                                 "this is not a typed array.");
    }
  }
  if (strcmp(owner, "Uint8Array") == 0 &&
      IsOneOf(name, {"setFromBase64", "setFromHex"})) {
    return ReportChromiumError(cx, JSEXN_TYPEERR, "this is not a typed array.");
  }

  if (strcmp(owner, "RegExp") == 0 && receiver.isObject() && !*accessor &&
      (strcmp(name, "test") == 0 || symbolName)) {
    // These call `exec`.
    name = "exec";
    symbolName = nullptr;
  }

  if (strcmp(owner, "Function") == 0) {
    if (IsOneOf(name, {"arguments", "caller"})) {
      return ReportChromiumError(
          cx, JSEXN_TYPEERR,
          "'caller', 'callee', and 'arguments' properties may not be accessed "
          "on strict mode functions or the arguments objects for calls to "
          "them");
    }
    if (strcmp(name, "bind") == 0) {
      return ReportChromiumError(cx, JSEXN_TYPEERR,
                                 "Bind must be called on a function");
    }
    if (IsOneOf(name, {"apply", "call"})) {
      return ReportChromiumError(
          cx, JSEXN_TYPEERR,
          "Function.prototype.% was called on %, which is % and not a function",
          {name, value.get(), KindWithArticle(receiver)});
    }
  }

  // V8 reports an object that is not a DateTimeFormat or a NumberFormat from the
  // abstract operation these two call.
  if (receiver.isObject() &&
      IsOneOf(owner, {"Intl.DateTimeFormat", "Intl.NumberFormat"}) &&
      (*accessor ? strcmp(name, "format") == 0
                 : strcmp(name, "resolvedOptions") == 0)) {
    return ReportChromiumError(
        cx, JSEXN_TYPEERR, "Method Unwrap% called on incompatible receiver %",
        {owner + strlen("Intl."), value.get()});
  }

  // The getters of a locale name themselves like methods.
  if (strcmp(owner, "Intl.Locale") == 0) {
    accessor = "";
  }

  return ReportChromiumError(
      cx, JSEXN_TYPEERR, "Method %%%% called on incompatible receiver %",
      {accessor, owner, builtin.isStatic ? "." : ".prototype.",
       symbolName ? symbolName.get() : name, value.get()});
}

bool js::ReportChromiumIteratorMethod(JSContext* cx, HandleValue object,
                                      HandleValue method) {
  UniqueChars objectText = ChromiumReceiverDescription(cx, object);
  UniqueChars methodText = ChromiumReceiverDescription(cx, method);
  return ReportChromiumError(
      cx, JSEXN_TYPEERR,
      "'%' returned for property 'Symbol(Symbol.iterator)' of object '%' is "
      "not a function",
      {methodText.get(), objectText.get()});
}

bool js::ReportChromiumNullStringReceiver(JSContext* cx, const char* name) {
  if (name[0] == '[') {
    return ReportChromiumError(cx, JSEXN_TYPEERR,
                               "String.prototype% called on null or undefined",
                               {name});
  }
  // The names these two were given first.
  if (strcmp(name, "trimStart") == 0) {
    name = "trimLeft";
  } else if (strcmp(name, "trimEnd") == 0) {
    name = "trimRight";
  }
  return ReportChromiumError(cx, JSEXN_TYPEERR,
                             "String.prototype.% called on null or undefined",
                             {name});
}

bool js::ReportChromiumNullReceiver(JSContext* cx, HandleFunction callee,
                                    bool* reported) {
  *reported = false;
  Builtin builtin;
  if (!FindBuiltin(cx, callee, &builtin) || builtin.isStatic ||
      !IsOneOf(builtin.owner, {"Array", "Object", "String"})) {
    return true;
  }
  UniqueChars nameBytes;
  const char* name = GetFunctionNameBytes(cx, callee, &nameBytes);
  if (!name) {
    return false;
  }
  if (strcmp(builtin.owner, "Array") == 0 &&
      !IsOneOf(name,
               {"concat", "every", "filter", "find", "findIndex", "findLast",
                "findLastIndex", "forEach", "indexOf", "map", "reduce",
                "reduceRight", "some"})) {
    return true;
  }
  if (strcmp(builtin.owner, "Object") == 0 &&
      strcmp(name, "toLocaleString") != 0) {
    return true;
  }
  *reported = true;
  return ReportChromiumError(cx, JSEXN_TYPEERR,
                             "%.prototype.% called on null or undefined",
                             {builtin.owner, name});
}

bool js::ReportChromiumConstructorCall(JSContext* cx, const char* name) {
  if (strcmp(name, "Promise") == 0) {
    return ReportChromiumError(
        cx, JSEXN_TYPEERR,
        "Promise constructor cannot be invoked without 'new'");
  }
  if (strncmp(name, "Temporal.", 9) == 0) {
    if (strcmp(name, "Temporal.PlainMonthDay") == 0) {
      // V8's own mistake.
      name = "Temporal.PlainYearMonth";
    }
    return ReportChromiumError(
        cx, JSEXN_TYPEERR, "Method invoked on an object that is not %.",
        {name});
  }
  return ReportChromiumError(cx, JSEXN_TYPEERR,
                             "Constructor % requires 'new'", {name});
}

UniqueChars js::ChromiumConstructorName(JSContext* cx, HandleObject object) {
  // What the objects hold is read without running script.
  RootedObject current(cx, object);
  if (object->hasDynamicPrototype()) {
    return DuplicateString(cx, "Object");
  }
  jsid id = NameToId(cx->names().constructor);
  for (current = object->staticPrototype();
       current && current->is<NativeObject>();
       current = current->staticPrototype()) {
    NativeObject* native = &current->as<NativeObject>();
    if (mozilla::Maybe<PropertyInfo> property = native->lookupPure(id)) {
      if (property->isDataProperty()) {
        const Value& value = native->getSlot(property->slot());
        if (value.isObject() && value.toObject().is<JSFunction>()) {
          RootedString name(
              cx,
              value.toObject().as<JSFunction>().fullExplicitOrInferredName());
          if (name && name->length()) {
            return EncodeChromiumMessage(cx, name);
          }
        }
      }
      break;
    }
    if (current->hasDynamicPrototype()) {
      break;
    }
  }
  return DuplicateString(cx, "Object");
}

void js::ReportChromiumMissingArguments(JSContext* cx, const char* function) {
  if (IsOneOf(function, {"Object.create", "Object.setPrototypeOf"})) {
    ReportChromiumError(
        cx, JSEXN_TYPEERR,
        "Object prototype may only be an Object or null: undefined");
  } else if (strcmp(function, "Error.captureStackTrace") == 0) {
    ReportChromiumError(cx, JSEXN_TYPEERR, "invalid_argument");
  } else if (strcmp(function, "Object.defineProperties") == 0) {
    ReportChromiumError(cx, JSEXN_TYPEERR,
                        "Object.defineProperties called on non-object");
  } else if (strcmp(function, "Math.sumPrecise") == 0) {
    ReportChromiumError(cx, JSEXN_TYPEERR,
                        "Math.sumPrecise called on null or undefined");
  } else if (strcmp(function, "AggregateError") == 0) {
    ReportChromiumError(cx, JSEXN_TYPEERR,
                        "undefined is not iterable (cannot read property "
                        "Symbol(Symbol.iterator))");
  } else {
    ReportChromiumError(cx, JSEXN_TYPEERR,
                        "Cannot convert undefined or null to object");
  }
}

// Whether |function| is the function of the self-hosted code called |name|.
static bool IsSelfHostedHelper(JSFunction* function, const char* name) {
  JSAtom* atom = function->maybePartialExplicitName();
  return atom && StringEqualsAscii(atom, name);
}

bool js::ReportChromiumSelfHostedError(JSContext* cx, unsigned errorNumber,
                                       const CallArgs& args, bool* handled) {
  *handled = true;

  // The builtin that runs, past the functions that implement it, and what it
  // was called with.
  RootedFunction callee(cx);
  RootedValue receiver(cx);
  RootedValueVector actuals(cx);
  Builtin builtin;
  {
    ScriptFrameIter iter(cx);
    while (!iter.done() && iter.isFunctionFrame() &&
           iter.callee(cx)->isSelfHostedOrIntrinsic()) {
      callee = iter.callee(cx);
      if (IsSelfHostedHelper(callee, "IteratorFlatMapGenerator")) {
        // Runs in a generator the helper object resumes.
        builtin.owner = "Iterator";
        callee = nullptr;
        break;
      }
      if (FindBuiltin(cx, callee, &builtin)) {
        receiver = iter.thisArgument(cx);
        bool ok = true;
        iter.unaliasedForEachActual(cx, [&](const Value& actual) {
          ok = ok && actuals.append(actual);
        });
        if (!ok) {
          return false;
        }
        break;
      }
      ++iter;
    }
  }
  auto actual = [&](size_t index) {
    return index < actuals.length() ? actuals[index].get() : UndefinedValue();
  };
  auto describe = [&](const Value& value) {
    RootedValue rooted(cx, value);
    return ChromiumReceiverDescription(cx, rooted);
  };
  UniqueChars nameBytes;
  const char* name =
      callee ? GetFunctionNameBytes(cx, callee, &nameBytes) : nullptr;
  if (callee && !name) {
    return false;
  }
  if (!name) {
    name = builtin.owner ? "flatMap" : "";
  }
  const char* owner = builtin.owner ? builtin.owner : "";
  const char* dot = builtin.isStatic ? "." : ".prototype.";

  // What an error is about, for errors that several checks share.
  auto isAbout = [&](const char* text) {
    return args.length() > 1 && args[1].isString() &&
           StringEqualsAscii(args[1].toString()->ensureLinear(cx), text);
  };

  switch (errorNumber) {
    case JSMSG_TYPED_ARRAY_DETACHED:
      return ReportChromiumDetachedBuffer(cx);

    case JSMSG_NON_TYPED_ARRAY_RETURNED:
      if (args.length() > 1 && builtin.owner) {
        return ReportChromiumError(
            cx, JSEXN_TYPEERR,
            "Method %%% called on incompatible receiver %",
            {strcmp(owner, "TypedArray") == 0 ? "%TypedArray%" : owner, dot,
             name, describe(args[1]).get()});
      }
      break;

    case JSMSG_ITERATOR_ZIP_STRICT_OPEN_ITERATOR:
      if (args.length() > 1 && args[1].isBoolean()) {
        return ReportChromiumError(
            cx, JSEXN_TYPEERR,
            "Iterators passed to Iterator.% in 'strict' mode must have the "
            "same length",
            {args[1].toBoolean() ? "zipKeyed" : "zip"});
      }
      break;

    case JSMSG_FLAGS_UNDEFINED_OR_NULL:
      if (strcmp(name, "matchAll") == 0) {
        return ReportChromiumError(
            cx, JSEXN_TYPEERR,
            "The .flags property of the argument to String.prototype.matchAll "
            "cannot be null or undefined");
      }
      return ReportChromiumNullStringReceiver(cx, name);

    case JSMSG_SET_NEGATIVE_SIZE:
      if (args.length() > 1) {
        return ReportChromiumError(cx, JSEXN_RANGEERR,
                                   "'%' is an invalid size",
                                   {describe(args[1]).get()});
      }
      break;

    case JSMSG_ITERATOR_ZIP_INVALID_OPTION_TYPE:
      if (isAbout("padding")) {
        return ReportChromiumError(cx, JSEXN_TYPEERR,
                                   "padding called on non-object");
      }
      [[fallthrough]];

    case JSMSG_ITERATOR_ZIP_INVALID_OPTION_VALUE:
      return ReportChromiumError(
          cx, JSEXN_TYPEERR,
          "Iterator.% mode must be 'shortest', 'longest', or 'strict'", {name});

    case JSMSG_NEGATIVE_LIMIT:
      return ReportChromiumError(cx, JSEXN_RANGEERR, "% must be positive",
                                 {describe(actual(0)).get()});

    case JSMSG_BAD_TOSORTED_ARG:
      return ReportChromiumError(
          cx, JSEXN_TYPEERR,
          "The comparison function must be either a function or undefined: %",
          {describe(actual(0)).get()});

    case JSMSG_BAD_GETTER_OR_SETTER:
      return ReportChromiumError(cx, JSEXN_TYPEERR,
                                 "Object.prototype.%: Expecting function",
                                 {name});

    case JSMSG_MISSING_FUN_ARG:
      return ReportChromiumError(cx, JSEXN_TYPEERR,
                                 "undefined is not a function");

    case JSMSG_NOT_FUNCTION:
      if (IsOneOf(name, {"getOrInsertComputed", "flatMap"}) &&
          IsOneOf(owner, {"Map", "WeakMap", "Iterator"})) {
        return ReportChromiumError(cx, JSEXN_TYPEERR,
                                   "%.prototype.% is not a function",
                                   {owner, name});
      }
      if (strcmp(owner, "TypedArray") == 0 &&
          IsOneOf(name, {"map", "toSorted"})) {
        if (strcmp(name, "toSorted") == 0) {
          return ReportChromiumError(
              cx, JSEXN_TYPEERR,
              "The comparison function must be either a function or "
              "undefined: %",
              {describe(actual(0)).get()});
        }
        return ReportChromiumError(
            cx, JSEXN_TYPEERR, "% is not a function",
            {describe(actual(builtin.isStatic ? 1 : 0)).get()});
      }
      if (strcmp(name, "groupBy") == 0) {
        return ReportChromiumError(cx, JSEXN_TYPEERR, "% is not a function",
                                   {describe(actual(1)).get()});
      }
      break;

    case JSMSG_NOT_CONSTRUCTOR:
      if (isAbout("@@species property of object's constructor") ||
          isAbout("constructor property")) {
        return ReportChromiumError(
            cx, JSEXN_TYPEERR,
            "object.constructor[Symbol.species] is not a constructor");
      }
      if (strcmp(owner, "Reflect") == 0) {
        const bool target = actual(0).isObject() &&
                            actual(0).toObject().isConstructor();
        return ReportChromiumError(cx, JSEXN_TYPEERR, "% is not a constructor",
                                   {describe(actual(target ? 2 : 0)).get()});
      }
      if (strcmp(owner, "TypedArray") == 0 && builtin.isStatic) {
        return ReportChromiumError(cx, JSEXN_TYPEERR, "% is not a constructor",
                                   {describe(receiver).get()});
      }
      break;

    case JSMSG_NOT_ITERABLE: {
      if (IsOneOf(name, {"fromEntries", "concat"})) {
        RootedValue iterable(cx, args[args.length() - 1]);
        if (strcmp(name, "concat") == 0 && args.length() > 2) {
          return ReportChromiumValueError(cx, JSEXN_TYPEERR,
                                          "% is not iterable", iterable);
        }
      }
      if (strcmp(name, "from") == 0 &&
          IsOneOf(owner, {"Array", "TypedArray"})) {
        return ReportChromiumError(
            cx, JSEXN_TYPEERR,
            "%.from requires that the property of the first argument, "
            "items[Symbol.iterator], when exists, be a function",
            {owner[0] == 'A' ? "%Array%" : "%TypedArray%"});
      }
      RootedValue iterable(cx, actual(0));
      UniqueChars value = ChromiumValueDescription(cx, iterable);
      return ReportChromiumError(
          cx, JSEXN_TYPEERR,
          "% is not iterable (cannot read property Symbol(Symbol.iterator))",
          {value.get()});
    }

    case JSMSG_OBJECT_REQUIRED_ARG: {
      RootedString which(cx, args[1].toString());
      UniqueChars argument = EncodeChromiumMessage(cx, which);
      if (!argument) {
        return false;
      }
      if (strcmp(argument.get(), "`argumentsList`") == 0) {
        return ReportChromiumError(
            cx, JSEXN_TYPEERR, "CreateListFromArrayLike called on non-object");
      }
      if (strcmp(argument.get(), "options") == 0) {
        return ReportChromiumError(cx, JSEXN_TYPEERR,
                                   "options called on non-object");
      }
      return ReportChromiumError(cx, JSEXN_TYPEERR, "%%% called on non-object",
                                 {owner, dot, name});
    }

    case JSMSG_OBJECT_REQUIRED:
      if (isAbout("object's 'constructor' property")) {
        return ReportChromiumError(
            cx, JSEXN_TYPEERR, "The .constructor property is not an object");
      }
      if (args.length() > 2) {
        if (strcmp(owner, "Set") == 0) {
          return ReportChromiumError(
              cx, JSEXN_TYPEERR, "Result of the keys method is not an object");
        }
        if (args[2].isObject() || IsOneOf(name, {"zip", "zipKeyed"})) {
          return ReportChromiumError(cx, JSEXN_TYPEERR, "% is not iterable",
                                     {describe(args[2]).get()});
        }
      }
      if (!builtin.owner) {
        break;
      }
      if (strcmp(owner, "RegExp") == 0 && !receiver.isObject()) {
        if (strncmp(name, "get ", 4) == 0) {
          return ReportChromiumError(
              cx, JSEXN_TYPEERR,
              "RegExp.prototype.% getter called on non-object %",
              {name + 4, describe(receiver).get()});
        }
        return ReportChromiumIncompatibleReceiver(cx, callee, receiver);
      }
      if (strcmp(owner, "Set") == 0) {
        return ReportChromiumError(cx, JSEXN_TYPEERR,
                                   "Set.prototype.% argument must be an object",
                                   {name});
      }
      return ReportChromiumError(cx, JSEXN_TYPEERR, "%%% called on non-object",
                                 {owner, dot, name});

    case JSMSG_INVALID_MAP_ITERABLE:
      if (args.length() > 2) {
        return ReportChromiumError(cx, JSEXN_TYPEERR,
                                   "Iterator value % is not an entry object",
                                   {describe(args[2]).get()});
      }
      break;

    case JSMSG_ITER_METHOD_RETURNED_PRIMITIVE:
      if (args.length() > 2) {
        return ReportChromiumError(cx, JSEXN_TYPEERR,
                                   "Iterator result % is not an object",
                                   {describe(args[2]).get()});
      }
      break;

    case JSMSG_GET_ITER_RETURNED_PRIMITIVE:
      return ReportChromiumError(
          cx, JSEXN_TYPEERR,
          "Result of the Symbol.iterator method is not an object");

    case JSMSG_INCOMPATIBLE_PROTO:
      if (strcmp(name, "finally") == 0) {
        return ReportChromiumError(
            cx, JSEXN_TYPEERR,
            "Promise.prototype.finally called on non-object");
      }
      if (callee && builtin.owner) {
        return ReportChromiumIncompatibleReceiver(cx, callee, receiver);
      }
      break;

    case JSMSG_INVALID_SKIP_COUNT:
      return ReportChromiumError(
          cx, JSEXN_TYPEERR,
          "skippedElements argument must be undefined or an integer");

    case JSMSG_OBJECT_REQUIRED_PROP_DESC: {
      RootedValue descriptor(cx, actual(2));
      return ReportChromiumValueError(
          cx, JSEXN_TYPEERR, "Property description must be an object: %",
          descriptor);
    }

    case JSMSG_UNEXPECTED_TYPE:
      if (strcmp(name, "groupBy") == 0) {
        return ReportChromiumError(cx, JSEXN_TYPEERR,
                                   "%.% called on null or undefined",
                                   {owner, name});
      }
      if (strcmp(owner, "Set") == 0) {
        return ReportChromiumError(cx, JSEXN_TYPEERR,
                                   "The .size property is NaN");
      }
      break;

    default:
      break;
  }
  *handled = false;
  return true;
}

bool js::ReportChromiumSelfHostedIteration(JSContext* cx, HandleValue value,
                                           CheckIsObjectKind kind,
                                           bool* handled) {
  *handled = false;
  ScriptFrameIter iter(cx);
  if (iter.done() || !iter.isFunctionFrame()) {
    return true;
  }
  JSFunction* function = iter.callee(cx);
  if (!function->isSelfHostedOrIntrinsic()) {
    return true;
  }
  if (kind == CheckIsObjectKind::IteratorReturn) {
    *handled = true;
    return ReportChromiumError(cx, JSEXN_TYPEERR,
                               "return called on non-object");
  }
  if (kind == CheckIsObjectKind::GetIterator &&
      IsSelfHostedHelper(function, "IteratorConcatGenerator")) {
    *handled = true;
    return ReportChromiumValueError(cx, JSEXN_TYPEERR, "% is not iterable",
                                    value);
  }
  return true;
}

// The description of a private name's symbol: `#a`, or the name of the class if
// it stands for the class' methods.
static UniqueChars PrivateNameDescription(JSContext* cx, HandleValue name) {
  RootedString description(cx, name.toSymbol()->description());
  return description ? EncodeChromiumMessage(cx, description)
                     : DuplicateString(cx, "");
}

// The class, as V8 calls it where it isn't static, or the name it gives a class
// without one for its static members.
static const char* ClassNameOf(const ChromiumPrivateName& declared) {
  if (declared.className) {
    return declared.className.get();
  }
  return declared.isStatic ? "." : "anonymous";
}

bool js::ReportChromiumBuiltinItems(JSContext* cx, HandleValue value,
                                    HandleValue method, bool* handled) {
  *handled = false;
  UniqueChars name = ChromiumRunningBuiltinName(cx);
  if (!name) {
    return false;
  }
  if (strcmp(name.get(), "Math.sumPrecise") != 0) {
    return true;
  }
  *handled = true;
  if (IsCallable(method)) {
    return ReportChromiumValueError(cx, JSEXN_TYPEERR, "% is not an iterator",
                                    value);
  }
  return method.isNullOrUndefined()
             ? ReportChromiumValueError(cx, JSEXN_TYPEERR, "% is not iterable",
                                        value)
             : ReportChromiumIteratorMethod(cx, value, method);
}

bool js::ReportChromiumPrivateError(JSContext* cx, ThrowMsgKind kind,
                                    HandleValue name, HandleValue receiver,
                                    jsbytecode* pc) {
  using Kind = ChromiumPrivateName::Kind;

  UniqueChars text = PrivateNameDescription(cx, name);
  if (!text) {
    return false;
  }
  const bool isMethod = text[0] != '#';
  ChromiumPrivateName declared;
  const bool found = FindChromiumPrivateName(cx, text.get(), false, declared);
  if (isMethod) {
    declared.kind = Kind::Method;
    if (!found) {
      // The brand is called like the class.
      declared.className = DuplicateString(cx, text.get());
      if (!declared.className) {
        return false;
      }
    }
  }
  // V8 checks for the brand of the class before it uses these.
  const bool isBranded =
      declared.kind == Kind::Method || declared.kind == Kind::Accessor;
  const char* className = ClassNameOf(declared);

  switch (kind) {
    case ThrowMsgKind::PrivateDoubleInit:
      if (!isBranded) {
        return ReportChromiumError(
            cx, JSEXN_TYPEERR, "Cannot initialize % twice on the same object",
            {text.get()});
      }
      [[fallthrough]];
    case ThrowMsgKind::PrivateBrandDoubleInit:
      return ReportChromiumError(
          cx, JSEXN_TYPEERR,
          "Cannot initialize private methods of class % twice on the same "
          "object",
          {className});

    case ThrowMsgKind::MissingPrivateOnGet:
    case ThrowMsgKind::MissingPrivateOnSet: {
      if (isBranded && declared.isStatic) {
        return ReportChromiumError(cx, JSEXN_TYPEERR,
                                   "Receiver must be class %", {className});
      }
      // An update reads first. Only an assignment picks its operands next.
      bool isRead = kind == ThrowMsgKind::MissingPrivateOnGet;
      if (!isRead && pc) {
        jsbytecode* next = GetNextPc(pc);
        if (JSOp(*next) == JSOp::Pop) {
          next = GetNextPc(next);
        }
        isRead = JSOp(*next) != JSOp::Pick;
      }
      if (receiver.isNullOrUndefined()) {
        return ReportChromiumError(
            cx, JSEXN_TYPEERR,
            isRead || isBranded
                ? "Cannot read properties of % (reading '%')"
                : "Cannot set properties of % (setting '%')",
            {receiver.isNull() ? "null" : "undefined",
             isBranded ? className : text.get()});
      }
      if (isBranded) {
        return ReportChromiumError(cx, JSEXN_TYPEERR,
                                   "Receiver must be an instance of class %",
                                   {className});
      }
      return ReportChromiumError(
          cx, JSEXN_TYPEERR,
          isRead ? "Cannot read private member % from an object whose class "
                   "did not declare it"
                 : "Cannot write private member % to an object whose class did "
                   "not declare it",
          {text.get()});
    }

    default:
      JS_ReportErrorNumberASCII(cx, GetErrorMessage, nullptr,
                                ThrowMsgKindToErrNum(kind));
      return false;
  }
}

bool js::ReportChromiumPrivateInError(JSContext* cx, HandleValue name,
                                      HandleValue object) {
  UniqueChars text = PrivateNameDescription(cx, name);
  if (!text) {
    return false;
  }
  // Members of an instance are searched by the brand, which is called like the
  // class.
  ChromiumPrivateName declared;
  FindChromiumPrivateName(cx, text.get(), false, declared);
  const char* key = text.get();
  if (text[0] != '#' ||
      (declared.kind == ChromiumPrivateName::Kind::Accessor &&
       !declared.isStatic)) {
    key = ClassNameOf(declared);
  }
  return ReportChromiumError(
      cx, JSEXN_TYPEERR, "Cannot use 'in' operator to search for '%' in %",
      {key, ChromiumReceiverDescription(cx, object).get()});
}

bool js::ReportChromiumPrivateMethodAssignment(JSContext* cx) {
  // The object and the brand of the method's class are below the value.
  RootedValue object(cx);
  RootedValue brand(cx);
  {
    FrameIter iter(cx);
    if (!iter.done() && iter.hasScript() && iter.numFrameSlots() >= 3) {
      object = iter.frameSlotValue(iter.numFrameSlots() - 3);
      brand = iter.frameSlotValue(iter.numFrameSlots() - 2);
    }
  }
  if (brand.isSymbol() && brand.toSymbol()->isPrivateName()) {
    bool hasBrand = false;
    if (object.isObject()) {
      RootedObject instance(cx, &object.toObject());
      RootedId id(cx, PropertyKey::Symbol(brand.toSymbol()));
      if (!HasOwnProperty(cx, instance, id, &hasBrand)) {
        return false;
      }
    }
    if (!hasBrand) {
      return ReportChromiumPrivateError(cx, ThrowMsgKind::MissingPrivateOnGet,
                                        brand, object, nullptr);
    }
  }
  ChromiumPrivateName method;
  FindChromiumPrivateName(cx, "", true, method);
  if (!method.name) {
    // The target of a pattern.
    FindChromiumPrivateName(cx, "", false, method);
  }
  return ReportChromiumError(cx, JSEXN_TYPEERR,
                             "Private method '%' is not writable",
                             {method.name ? method.name.get() : "#"});
}
