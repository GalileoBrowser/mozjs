/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "vm/NativeCallSite.h"
#include <cstring>
#include "jsapi.h"
#include "builtin/Number.h"
#include "builtin/Array.h"
#include "builtin/MapObject.h"
#include "js/CallArgs.h"
#include "js/experimental/JitInfo.h"
#include "js/Conversions.h"
#include "js/PropertySpec.h"
#include "js/String.h"
#include "js/Wrapper.h"
#include "js/friend/StackLimits.h"
#include "js/friend/WindowProxy.h"
#include "proxy/Proxy.h"
#include "util/Identifier.h"
#include "util/StringBuilder.h"
#include "vm/GlobalObject.h"
#include "vm/ArrayObject.h"
#include "vm/ChromiumErrors.h"
#include "vm/JSFunction.h"
#include "vm/JSScript.h"
#include "vm/NativeObject.h"
#include "vm/Compartment.h"
#include "vm/GeneratorObject.h"
#include "vm/Iteration.h"
#include "vm/JSAtomUtils.h"
#include "vm/NativeStackFrameData.h"
#include "vm/NativeFunctionDebugName.h"
#include "vm/NativeBuiltinMetadata.h"
#include "vm/NativeStackTraceDiagnostic.h"
#include "vm/PlainObject.h"
#include "vm/Realm.h"
#include "vm/SavedFrame.h"
#include "vm/SavedStacks.h"
#include "vm/Shape.h"
#include "vm/JSContext-inl.h"
#include "vm/JSObject-inl.h"
#include "vm/JSScript-inl.h"
#include "vm/ObjectOperations-inl.h"
#include "jit/InlinableNatives.h"
#include "wasm/WasmChromium.h"
#include "wasm/WasmInstance.h"
#include "wasm/WasmJS.h"
using namespace js;

namespace {
class NativeCallSite : public NativeObject {
 public:
  static const JSClass class_;
  enum { Frame, HideObjects, SlotCount };
};
const JSClass NativeCallSite::class_ = {
    "CallSite", JSCLASS_HAS_RESERVED_SLOTS(NativeCallSite::SlotCount)};
enum class Method {
  This, Function, FunctionName, TypeName, MethodName, FileName, ScriptName,
  Line, Column, EvalOrigin, Toplevel, Eval, Native, Constructor, Async,
  PromiseAll, PromiseIndex, String, Position, EnclosingLine, EnclosingColumn,
  ScriptHash
};

// NameFunctions records a lexical path separated by '/' and marks
// anonymous contributors with '<'. Only a dotted assignment is a function
// name here. Authored names never go through this debugger-name decoder.
bool AssignedFunctionName(JSContext* cx, Handle<JSAtom*> atom,
                          MutableHandleValue out) {
  out.setNull();
  size_t length = atom->length();
  size_t first = length;
  while (first && atom->latin1OrTwoByteChar(first - 1) != '/') first--;
  size_t part = first;
  size_t prototype = length;
  for (size_t end = first; end <= length; end++) {
    if (end != length && atom->latin1OrTwoByteChar(end) != '.') continue;
    if (part == end) return true;
    JS::AutoCheckCannotGC nogc;
    bool identifier = atom->hasLatin1Chars()
        ? IsIdentifier(atom->latin1Chars(nogc) + part, end - part)
        : IsIdentifier(atom->twoByteChars(nogc) + part, end - part);
    if (!identifier) return true;
    if (part != first && end != length &&
        end - part == cx->names().prototype->length() &&
        HasSubstringAt(atom, cx->names().prototype, part)) {
      prototype = part;
    }
    if (end == length && part == first) return true;
    part = end + 1;
  }

  JSStringBuilder name(cx);
  if (!name.appendSubstring(atom, first, prototype - first)) return false;
  if (prototype != length) {
    size_t suffix = prototype + cx->names().prototype->length() + 1;
    if (!name.appendSubstring(atom, suffix, length - suffix)) return false;
  }
  JSString* result = name.finishString();
  if (!result) return false;
  out.setString(result);
  return true;
}

// V8's Builtins::NameForStackTrace(). A few functions say what they belong to.
const char* ChromiumBuiltinName(const JSFunction& function) {
  if (!function.isNativeFun() || !function.hasJitInfo() ||
      function.jitInfo()->type() != JSJitInfo::InlinableNative) {
    return nullptr;
  }
  switch (function.jitInfo()->inlinableNative) {
#define DATA_VIEW_METHOD(NAME)              \
  case jit::InlinableNative::DataViewGet##NAME: \
    return "DataView.prototype.get" #NAME;  \
  case jit::InlinableNative::DataViewSet##NAME: \
    return "DataView.prototype.set" #NAME;
    DATA_VIEW_METHOD(Int8)
    DATA_VIEW_METHOD(Uint8)
    DATA_VIEW_METHOD(Int16)
    DATA_VIEW_METHOD(Uint16)
    DATA_VIEW_METHOD(Int32)
    DATA_VIEW_METHOD(Uint32)
    DATA_VIEW_METHOD(Float16)
    DATA_VIEW_METHOD(Float32)
    DATA_VIEW_METHOD(Float64)
    DATA_VIEW_METHOD(BigInt64)
    DATA_VIEW_METHOD(BigUint64)
#undef DATA_VIEW_METHOD
    case jit::InlinableNative::DataViewByteLength:
      return "get DataView.prototype.byteLength";
    case jit::InlinableNative::StringIndexOf:
      return "String.indexOf";
    case jit::InlinableNative::StringToLowerCase:
      return "String.toLowerCase";
    case jit::InlinableNative::StringToLocaleLowerCase:
      return "String.toLocaleLowerCase";
    default:
      return nullptr;
  }
}

// V8's names of what made the objects that this engine has classes for, where
// they are different.
const char* ChromiumClassName(JSObject* object) {
  if (object->is<MapIteratorObject>()) return "MapIterator";
  if (object->is<SetIteratorObject>()) return "SetIterator";
  if (object->is<StringIteratorObject>()) return "StringIterator";
  if (object->is<RegExpStringIteratorObject>()) return "RegExpStringIterator";
  return nullptr;
}

// V8's JSFunction::GetDebugName(). The |name| property counts if it is not the
// one that the function was created with.
bool ChromiumFunctionName(JSContext* cx, HandleFunction function,
                          MutableHandleValue out) {
  out.setNull();
  if (HasNativeIntrinsicFunctionName(function)) {
    return true;
  }
  JSAutoRealm ar(cx, function);
  Rooted<JSAtom*> atom(cx);
  if (!function->getDisplayAtom(cx, &atom)) {
    return false;
  }
  if (function->isSelfHostedOrIntrinsic() && function->hasGuessedAtom()) {
    // A closure of this engine's own code.
    return true;
  }
  if (function->hasResolvedName()) {
    RootedValue name(cx);
    bool isChanged = true;
    if (function->containsPure(cx->names().name)) {
      if (!GetPropertyPure(cx, function, NameToId(cx->names().name),
                           name.address())) {
        name.setUndefined();
      }
      if (name.isString()) {
        // It can have been read only. HasNativeDynamicFunctionName() is set if
        // it was replaced by the same.
        const JSAtom* original =
            atom && !function->hasGuessedAtom() ? atom.get() : cx->emptyString();
        JSLinearString* linear = name.toString()->ensureLinear(cx);
        if (!linear) {
          return false;
        }
        isChanged = !EqualStrings(linear, original) ||
                    HasNativeDynamicFunctionName(function);
      }
    } else {
      // Deleted: that of Function.prototype is the empty string. V8 doesn't see
      // that of another function, unless it was changed.
      JSObject* proto = function->staticPrototype();
      while (proto && proto->is<JSFunction>() &&
             proto != cx->global()->maybeGetPrototype(JSProto_Function)) {
        proto = proto->staticPrototype();
      }
      isChanged = proto && proto == function->staticPrototype();
      if (isChanged && !GetPropertyPure(cx, proto, NameToId(cx->names().name),
                                        name.address())) {
        name.setUndefined();
      }
    }
    if (name.isString() && isChanged) {
      if (!name.toString()->empty()) {
        out.set(name);
      }
      return true;
    }
  }
  if (atom && !atom->empty()) {
    out.setString(atom);
  }
  return true;
}

// Native pure reads never invoke authored name getters or proxy traps.
bool FunctionName(JSContext* cx, HandleObject function, MutableHandleValue out,
                  bool stackFrame = false) {
  out.setNull();
  if (!function) return true;
  RootedObject actual(cx, CheckedUnwrapStatic(function));
  if (!actual || !actual->is<JSFunction>()) return true;
  RootedValue name(cx);
  if (stackFrame && UsesChromiumErrors(cx)) {
    if (const char* known = ChromiumBuiltinName(actual->as<JSFunction>())) {
      JSString* text = JS_NewStringCopyZ(cx, known);
      if (!text) return false;
      out.setString(text);
      return true;
    }
    if (!ChromiumFunctionName(cx, actual.as<JSFunction>(), &name) ||
        !cx->compartment()->wrap(cx, &name)) {
      return false;
    }
    out.set(name);
    return true;
  }
  {
    JSAutoRealm ar(cx, actual);
    bool dynamic = stackFrame && HasNativeDynamicFunctionName(actual);
    bool intrinsic = dynamic && HasNativeIntrinsicFunctionName(actual);
    if (intrinsic) {
      // A constructor-generated public name is not an authored debugger name.
      // Reads/materialization do not alter this actual property provenance.
      name.setNull();
    } else if (!GetPropertyPure(cx, actual, NameToId(cx->names().name), name.address()) ||
        !name.isString()) {
      if (dynamic) {
        // Pure access skips authored getters. Non-string data and absent data
        // fall back to the actual factory's empty implicit debugger name.
        name.setNull();
      } else {
        Rooted<JSAtom*> atom(cx);
        if (!actual->as<JSFunction>().getDisplayAtom(cx, &atom)) return false;
        if (stackFrame && atom && actual->as<JSFunction>().hasGuessedAtom()) {
          if (!AssignedFunctionName(cx, atom, &name)) return false;
        } else {
          name = atom && !atom->empty() ? StringValue(atom) : NullValue();
        }
      }
    }
    if (name.isString() && name.toString()->empty()) name.setNull();
  }
  if (!cx->compartment()->wrap(cx, &name)) return false;
  out.set(name);
  return true;
}

const char* InitializerName(HandleObject function, HandleValue receiver) {
  JSObject* actual = function ? CheckedUnwrapStatic(function) : nullptr;
  if (!actual || !actual->is<JSFunction>()) return nullptr;
  JSFunction& fun = actual->as<JSFunction>();
  // The parser synthesizes methods for fields and static blocks, as well
  // as constructors and accessors that retain their own names.
  if (!fun.isSyntheticFunction() || fun.isClassConstructor() ||
      fun.isGetter() || fun.isSetter()) {
    return nullptr;
  }
  if (!receiver.isObject()) return nullptr;
  JSObject* object = CheckedUnwrapStatic(&receiver.toObject());
  if (!object) return nullptr;
  if (object->is<JSFunction>() && object->as<JSFunction>().isClassConstructor()) {
    return "<static_initializer>";
  }
  return "<instance_members_initializer>";
}

bool IsGlobalReceiver(HandleValue receiver) {
  if (!receiver.isObject()) return false;
  JSObject* actual = CheckedUnwrapStatic(&receiver.toObject());
  return actual && (actual->is<GlobalObject>() || js::IsWindowProxy(actual));
}
// V8's JSReceiver::GetConstructorName().
bool ChromiumConstructorName(JSContext* cx, HandleObject object,
                             MutableHandleValue out) {
  JSAutoRealm ar(cx, object);
  if (object->is<IteratorHelperObject>() ||
      object->is<WrapForValidIteratorObject>()) {
    out.setString(cx->names().Iterator);
    return true;
  }
  const char* className = ChromiumClassName(object);
  if (!className && object->is<AbstractGeneratorObject>()) {
    // The function that it is the generator of.
    JSFunction* callee = object->as<AbstractGeneratorObject>().maybeCallee();
    if (callee) {
      RootedFunction function(cx, callee);
      if (!ChromiumFunctionName(cx, function, out)) {
        return false;
      }
      if (out.isString()) {
        return true;
      }
    }
  }
  if (className) {
    JSString* name = JS_NewStringCopyZ(cx, className);
    if (!name) {
      return false;
    }
    out.setString(name);
    return true;
  }

  auto constructorOf = [&](HandleObject holder, MutableHandleValue name) {
    RootedValue constructor(cx);
    if (!holder->is<NativeObject>() ||
        !holder->as<NativeObject>().containsPure(cx->names().constructor) ||
        !GetPropertyPure(cx, holder, NameToId(cx->names().constructor),
                         constructor.address()) ||
        !constructor.isObject() || !constructor.toObject().is<JSFunction>()) {
      return true;
    }
    RootedFunction function(cx, &constructor.toObject().as<JSFunction>());
    if (!ChromiumFunctionName(cx, function, name)) {
      return false;
    }
    if (name.isString() &&
        StringEqualsLiteral(&name.toString()->asLinear(), "Object")) {
      name.setNull();
    }
    return true;
  };

  // What created the object, unless that was a derived class or the object is
  // a prototype itself. An object does not say here, but its prototype does.
  RootedObject proto(cx, object->staticPrototype());
  if (proto && !object->isUsedAsPrototype()) {
    if (object->is<PlainObject>() && !IsCrossCompartmentWrapper(proto)) {
      RootedObject user(cx, ObjectRealm::get(proto).getPrototypeUser(proto));
      if (user) {
        if (!ChromiumFunctionName(cx, user.as<JSFunction>(), out)) {
          return false;
        }
        if (out.isString() &&
            !StringEqualsLiteral(&out.toString()->asLinear(), "Object")) {
          return true;
        }
        out.setNull();
      }
    }
    RootedValue constructor(cx);
    if (proto->is<NativeObject>() &&
        proto->as<NativeObject>().containsPure(cx->names().constructor) &&
        GetPropertyPure(cx, proto, NameToId(cx->names().constructor),
                        constructor.address()) &&
        constructor.isObject() && constructor.toObject().is<JSFunction>() &&
        !constructor.toObject().as<JSFunction>().isDerivedClassConstructor()) {
      RootedValue prototype(cx);
      RootedObject function(cx, &constructor.toObject());
      if (GetPropertyPure(cx, function, NameToId(cx->names().prototype),
                          prototype.address()) &&
          prototype.isObject() && &prototype.toObject() == proto) {
        if (!constructorOf(proto, out)) {
          return false;
        }
        if (out.isString()) {
          return true;
        }
      }
    }
  }

  const jsid tagId =
      PropertyKey::Symbol(cx->wellKnownSymbols().toStringTag);
  RootedObject current(cx, object);
  while (current && current->is<NativeObject>()) {
    RootedValue tag(cx);
    if (current->as<NativeObject>().containsPure(tagId) &&
        GetPropertyPure(cx, current, tagId, tag.address()) && tag.isString()) {
      out.set(tag);
      return true;
    }
    if (current != object) {
      if (!constructorOf(current, out)) {
        return false;
      }
      if (out.isString()) {
        return true;
      }
    }
    if (current->hasDynamicPrototype()) {
      break;
    }
    current = current->staticPrototype();
  }
  // V8 has no classes for prototypes, nor for what a class made that extends
  // Iterator.
  const char* fallback = object->getClass()->name;
  JSString* name = JS_NewStringCopyZ(
      cx, std::strchr(fallback, '.') || std::strcmp(fallback, "Iterator") == 0
              ? "Object"
              : fallback);
  if (!name) {
    return false;
  }
  out.setString(name);
  return true;
}

bool TypeName(JSContext* cx, HandleValue receiver, MutableHandleValue out) {
  out.setNull();
  if (receiver.isNullOrUndefined() || receiver.isMagic() ||
      IsGlobalReceiver(receiver)) return true;
  RootedObject object(cx, ToObject(cx, receiver));
  if (!object) return false;
  RootedObject actual(cx, CheckedUnwrapStatic(object));
  if (!actual) return true;
  if (actual->is<ProxyObject>()) {
    RootedString name(cx, JS_NewStringCopyZ(cx, "Proxy"));
    if (!name) return false;
    out.setString(name);
    return true;
  }
  if (actual->is<JSFunction>()) {
    if (!FunctionName(cx, actual, out, UsesChromiumErrors(cx))) return false;
    if (out.isString()) return true;
  }
  if (UsesChromiumErrors(cx)) {
    return ChromiumConstructorName(cx, actual, out) &&
           cx->compartment()->wrap(cx, out);
  }
  RootedValue constructor(cx);
  {
    JSAutoRealm ar(cx, actual);
    if (!GetPropertyPure(cx, actual, NameToId(cx->names().constructor),
                         constructor.address())) constructor.setUndefined();
  }
  if (!cx->compartment()->wrap(cx, &constructor)) return false;
  if (constructor.isObject()) {
    RootedObject function(cx, &constructor.toObject());
    if (!FunctionName(cx, function, out)) return false;
    if (out.isString()) return true;
  }
  RootedString name(cx, JS_NewStringCopyZ(cx, actual->getClass()->name));
  if (!name) return false;
  out.setString(name);
  return true;
}
bool SameFunction(JSObject* candidate, JSObject* function) {
  return candidate && CheckedUnwrapStatic(candidate) == function;
}
// V8's CallSiteInfo::GetMethodName(). A property with the name that the
// function was created with goes before a search for any that holds it.
bool ChromiumMethodName(JSContext* cx, HandleObject object,
                        HandleFunction function, MutableHandleValue out) {
  Rooted<JSAtom*> name(cx, function->maybePartialDisplayAtom());
  if (name) {
    const size_t length = name->length();
    size_t start = 0;
    if (function->hasGuessedAtom()) {
      for (start = length; start && name->latin1OrTwoByteChar(start - 1) != '.';
           start--) {
      }
    } else if (length >= 4 && name->latin1OrTwoByteChar(3) == ' ' &&
               name->latin1OrTwoByteChar(1) == 'e' &&
               name->latin1OrTwoByteChar(2) == 't' &&
               (name->latin1OrTwoByteChar(0) == 'g' ||
                name->latin1OrTwoByteChar(0) == 's')) {
      start = 4;
    }
    if (start) {
      JSLinearString* part = NewDependentString(cx, name, start, length - start);
      name = part ? AtomizeString(cx, part) : nullptr;
      if (!name) return false;
    }
  }

  JS::AutoCheckCannotGC nogc;
  auto holds = [&](NativeObject& holder, const PropertyInfo& property) {
    if (property.isAccessorProperty()) {
      return SameFunction(holder.getGetter(property), function) ||
             SameFunction(holder.getSetter(property), function);
    }
    if (!property.isDataProperty()) return false;
    const Value& value = holder.getSlot(property.slot());
    return value.isObject() && SameFunction(&value.toObject(), function);
  };
  // The global object isn't looked at this way.
  if (name && !name->empty() && !object->is<GlobalObject>()) {
    uint32_t index;
    const jsid key = name->isIndex(&index) && index <= PropertyKey::IntMax
                         ? PropertyKey::Int(int32_t(index))
                         : PropertyKey::NonIntAtom(name);
    for (JSObject* current = object; current && current->is<NativeObject>();
         current = current->staticPrototype()) {
      auto& native = current->as<NativeObject>();
      bool found = false, matches = false;
      if (key.isInt() && native.containsDenseElement(uint32_t(key.toInt()))) {
        const Value& value = native.getDenseElement(uint32_t(key.toInt()));
        found = true;
        matches = value.isObject() && SameFunction(&value.toObject(), function);
      } else if (mozilla::Maybe<PropertyInfo> property = native.lookupPure(key)) {
        found = true;
        matches = holds(native, *property);
      }
      if (matches) {
        out.setString(name);
        return true;
      }
      if (found) break;
    }
  }

  JSString* inferred = nullptr;
  for (JSObject* current = object; current && current->is<NativeObject>();
       current = current->staticPrototype()) {
    auto& native = current->as<NativeObject>();
    for (ShapePropertyIter<NoGC> it(native.shape()); !it.done(); it++) {
      if (!it->key().isString() || !it->enumerable() || !holds(native, *it) ||
          it->key().toString() == inferred) {
        continue;
      }
      if (inferred) return true;
      inferred = it->key().toString();
    }
  }
  if (inferred) out.setString(inferred);
  return true;
}

bool MethodName(JSContext* cx, HandleValue receiver, HandleObject function,
                MutableHandleValue out) {
  out.setNull();
  if (!function || receiver.isNullOrUndefined() || receiver.isMagic()) return true;
  RootedObject object(cx, ToObject(cx, receiver));
  RootedObject actualFunction(cx, CheckedUnwrapStatic(function));
  if (!object) return false;
  if (!actualFunction) return true;
  object = CheckedUnwrapStatic(object);
  if (UsesChromiumErrors(cx)) {
    if (!object || !actualFunction->is<JSFunction>() ||
        InitializerName(function, receiver)) {
      return true;
    }
    if (js::IsWindowProxy(object)) {
      object = ToWindowIfWindowProxy(object);
    }
    return ChromiumMethodName(cx, object, actualFunction.as<JSFunction>(), out) &&
           cx->compartment()->wrap(cx, out);
  }
  if (!object || !object->is<NativeObject>()) return true;
  Rooted<JSAtom*> exactName(cx, actualFunction->is<JSFunction>()
      ? actualFunction->as<JSFunction>().maybePartialDisplayAtom() : nullptr);
  RootedString inferred(cx);
  bool ambiguous = false;
  {
    JS::AutoCheckCannotGC nogc;
    // Raw shape/prototype inspection stops at proxies and cannot run page code.
    for (JSObject* current = object; current && current->is<NativeObject>();
         current = current->staticPrototype()) {
      auto& native = current->as<NativeObject>();
      for (ShapePropertyIter<NoGC> it(native.shape()); !it.done(); it++) {
        auto property = it.get();
        jsid id = property.key();
        if (!id.isString()) continue;
        bool match = false;
        if (property.isAccessorProperty()) {
          match = SameFunction(native.getGetter(property), actualFunction) ||
                  SameFunction(native.getSetter(property), actualFunction);
        } else if (property.isDataProperty()) {
          const Value& value = native.getSlot(property.slot());
          match = value.isObject() && SameFunction(&value.toObject(), actualFunction);
        }
        if (!match) continue;
        if (exactName && id.toAtom() == exactName) {
          out.setString(exactName);
          return true;
        }
        if (!property.enumerable()) continue;
        JSString* name = id.toString();
        if (inferred && inferred != name) ambiguous = true;
        else inferred = name;
      }
    }
  }
  if (inferred && !ambiguous) out.setString(inferred);
  return cx->compartment()->wrap(cx, out);
}
bool AppendNumber(JSStringBuilder& builder, uint32_t number) {
  Int32ToCStringBuf buffer;
  size_t length;
  const char* text = Uint32ToCString(&buffer, number, &length);
  return builder.append(text, length);
}
bool EvalOrigin(JSContext* cx, HandleObject source, MutableHandleValue out) {
  out.setUndefined();
  if (!source) return true;
  RootedObject actual(cx, CheckedUnwrapStatic(source));
  if (!actual || !actual->is<ScriptSourceObject>()) return true;
  AutoCheckRecursionLimit recursion(cx);
  if (!recursion.check(cx)) return false;
  RootedString origin(cx);
  {
    JSAutoRealm ar(cx, actual);
    auto& object = actual->as<ScriptSourceObject>();
    ScriptSource* scriptSource = object.source();
    if (scriptSource->hasDisplayURL()) {
      origin = JS_NewUCStringCopyZ(cx, scriptSource->displayURL());
      if (!origin) return false;
    } else {
      Rooted<BaseScript*> intro(cx, object.unwrappedIntroductionScript());
      Rooted<JSAtom*> name(cx);
      const bool isChromium = UsesChromiumErrors(cx);
      // Guessed atoms describe the enclosing syntactic location for the
      // debugger. Only explicit or inferred names identify an eval caller.
      if (intro && intro->function() &&
          (isChromium || !intro->function()->hasGuessedAtom()) &&
          !HasNativeIntrinsicFunctionName(intro->function()) &&
          !intro->function()->getDisplayAtom(cx, &name)) {
        return false;
      }
      JSStringBuilder builder(cx);
      if (!builder.append("eval at ") ||
          !(name && !name->empty() ? builder.append(name)
                                   : builder.append("<anonymous>"))) {
        return false;
      }
      if (intro) {
        if (!builder.append(" (")) return false;
        if (NativeStackFrameData::isEvalSource(intro->scriptSource())) {
          RootedObject parentSource(cx, intro->sourceObject());
          RootedValue parentOrigin(cx);
          if (!EvalOrigin(cx, parentSource, &parentOrigin)) return false;
          if (!(parentOrigin.isString() ? builder.append(parentOrigin.toString())
                                       : builder.append("unknown source"))) return false;
        } else {
          const char* filename = intro->scriptSource()->filename();
          RootedString file(cx, filename ? JS_NewStringCopyUTF8Z(
              cx, JS::ConstUTF8CharsZ(filename, std::strlen(filename))) : nullptr);
          if (filename && !file) return false;
          if (!(file ? builder.append(file) : builder.append("unknown source"))) return false;
          if (intro->hasBytecode() && scriptSource->hasIntroductionOffset()) {
            JSScript* script = intro->asJSScript();
            uint32_t offset = scriptSource->introductionOffset();
            if (offset < script->length()) {
              JS::LimitedColumnNumberOneOrigin column;
              uint32_t line = PCToLineNumber(script, script->offsetToPC(offset), &column);
              uint32_t columnNumber = column.oneOriginValue();
              if (isChromium) {
                // V8 counts from the start of the script here, not from that
                // of the document that contains it.
                const uint32_t startLine = intro->scriptSource()->startLine();
                if (line == startLine) {
                  columnNumber -=
                      intro->scriptSource()->startColumn().oneOriginValue() - 1;
                }
                line -= startLine - 1;
              }
              if (!builder.append(':') || !AppendNumber(builder, line) ||
                  !builder.append(':') ||
                  !AppendNumber(builder, columnNumber)) return false;
            }
          }
        }
        if (!builder.append(')')) return false;
      }
      origin = builder.finishString();
      if (!origin) return false;
    }
  }
  out.setString(origin);
  return cx->compartment()->wrap(cx, out);
}

// No source text is copied into a stack frame. Only structured CallSite
// requests pin the source, after the same principals check as the other
// accessors. Source offsets are zero-based, lines and columns are one-based.
extern "C" void mozjs_callsite_script_hash(const void* source, size_t length,
                                           bool utf16, bool parenthesized,
                                           uint8_t* digest);

// A dynamic function's script is the parenthesized expression containing
// its source. SpiderMonkey stores only the function text. The leading '('
// shifts absolute offsets and first-line columns, including in nested frames.
bool IsDynamicScript(ScriptSource* source) {
  return source->isFunctionBody() &&
         NativeStackFrameData::isEvalSource(source);
}

bool AdjustDynamicColumn(JSContext* cx, ScriptSource* source,
                         HandleObject function, uint32_t* column) {
  ++*column;  // The expression's opening parenthesis.
  JSObject* callee = function ? CheckedUnwrapStatic(function) : nullptr;
  if (!callee || !callee->is<JSFunction>()) return true;
  JSFunction& fun = callee->as<JSFunction>();
  // Standalone functions count default parameters from the parameter list.
  // In nested functions the first-line column already includes the prelude.
  ScriptSource::DataReader reader(source);
  if (!reader.hasSourceText() || !fun.hasBaseScript() ||
      fun.baseScript()->scriptSource() != source ||
      fun.baseScript()->toStringStart() != 0 ||
      !reader->hasSourceType<char16_t>()) {
    return true;
  }
  UncompressedSourceCache::AutoHoldEntry holder;
  const char16_t* units = reader->units<char16_t>(cx, holder, 0, reader->length());
  if (!units) return false;
  for (size_t i = 0; i < reader->length(); i++) {
    if (units[i] == '(') {
      *column += uint32_t(i);
      break;
    }
  }
  return true;
}

template <typename CharT>
size_t CallSiteLineBreak(const CharT* text, size_t length) {
  if (text[0] == '\r') return length >= 2 && text[1] == '\n' ? 2 : 1;
  if (text[0] == '\n') return 1;
  if constexpr (sizeof(CharT) == 2) {
    return text[0] == 0x2028 || text[0] == 0x2029 ? 1 : 0;
  } else {
    // U+2028 and U+2029 in UTF-8.
    return length >= 3 && uint8_t(text[0]) == 0xe2 &&
                   uint8_t(text[1]) == 0x80 &&
                   (uint8_t(text[2]) == 0xa8 || uint8_t(text[2]) == 0xa9)
               ? 3 : 0;
  }
}

template <typename Unit>
bool ReadSourceField(JSContext* cx, ScriptSource* source,
                     const ScriptSource::DataReader& reader, Method field,
                     uint32_t line, uint32_t column, uint32_t functionStart,
                     MutableHandleValue out) {
  const bool enclosing = field == Method::EnclosingLine ||
                         field == Method::EnclosingColumn;
  const uint32_t prefix = IsDynamicScript(source) ? 1 : 0;
  size_t length = enclosing ? functionStart : reader->length();
  MOZ_ASSERT(length <= reader->length());
  uint32_t current = source->startLine();
  uint32_t initialColumn = source->startColumn().oneOriginValue();
  const uint32_t startOffset = source->startOffset();
  if (enclosing && length <= startOffset) {
    out.setNumber(field == Method::EnclosingLine ? current
                                                  : initialColumn + prefix);
    return true;
  }

  uint32_t lineStart = startOffset;
  {
    UncompressedSourceCache::AutoHoldEntry holder;
    const auto* text = reader->unitsChars<Unit>(cx, holder, 0, length);
    if (!text) return false;
    if (field == Method::ScriptHash) {
      uint8_t digest[32];
      mozjs_callsite_script_hash(text, length, sizeof(Unit) == 2, prefix != 0,
                                  digest);
      constexpr char hex[] = "0123456789abcdef";
      char result[64];
      for (size_t i = 0; i < sizeof(digest); i++) {
        result[2 * i] = hex[digest[i] >> 4];
        result[2 * i + 1] = hex[digest[i] & 15];
      }
      JSString* hash = JS_NewStringCopyN(cx, result, sizeof(result));
      if (!hash) return false;
      out.setString(hash);
      return true;
    }

    for (size_t i = startOffset; i < length && (enclosing || current < line);) {
      size_t width = CallSiteLineBreak(text + i, length - i);
      if (!width) {
        i++;
        continue;
      }
      i += width;
      current++;
      initialColumn = 1;
      lineStart = uint32_t(i);
    }
  }

  if (field == Method::EnclosingLine) {
    out.setNumber(current);
    return true;
  }
  uint32_t start, base;
  if (!reader->utf16SourcePosition(cx, lineStart, &start) ||
      !reader->utf16SourcePosition(cx, startOffset, &base)) {
    return false;
  }
  if (field == Method::EnclosingColumn) {
    uint32_t offset;
    if (!reader->utf16SourcePosition(cx, functionStart, &offset)) return false;
    out.setNumber(double(offset - start) + initialColumn +
                  (lineStart ? 0 : prefix));
  } else if (current == line && column >= initialColumn) {
    out.setNumber(double(start - base) + (column - initialColumn) + prefix);
  }
  return true;
}

// V8 counts from the start of a script that gives itself a name, even if it is
// in the middle of a document.
void SubtractScriptStart(JSObject* sourceObject, uint32_t* line,
                         uint32_t* column) {
  JSObject* actual = sourceObject ? CheckedUnwrapStatic(sourceObject) : nullptr;
  if (!actual || !actual->is<ScriptSourceObject>()) {
    return;
  }
  ScriptSource* source = actual->as<ScriptSourceObject>().source();
  const uint32_t startLine = source->startLine();
  if (!source->hasDisplayURL() || *line < startLine) {
    return;
  }
  const uint32_t startColumn = source->startColumn().oneOriginValue();
  if (*line == startLine && *column >= startColumn) {
    *column -= startColumn - 1;
  }
  *line -= startLine - 1;
}

bool ReadCallSiteSource(JSContext* cx, HandleObject sourceObject,
                        HandleObject function, Handle<SavedFrame*> frame,
                        uint32_t flags, Method field, MutableHandleValue out) {
  if (field == Method::ScriptHash) out.setString(cx->emptyString());
  if (field == Method::Position) out.setInt32(0);
  if (!sourceObject || (flags & (NativeStackFrameData::PublicBuiltin |
                                 NativeStackFrameData::Wasm))) {
    return true;
  }
  RootedObject actual(cx, CheckedUnwrapStatic(sourceObject));
  if (!actual || !actual->is<ScriptSourceObject>()) return true;
  JSAutoRealm ar(cx, actual);
  ScriptSource* source = actual->as<ScriptSourceObject>().source();
  ScriptSource::DataReader reader(source);
  if (!reader.hasSourceText()) return true;
  uint32_t functionStart = 0;
  if (function && (field == Method::EnclosingLine ||
                   field == Method::EnclosingColumn)) {
    JSObject* callee = CheckedUnwrapStatic(function);
    if (!callee || !callee->is<JSFunction>()) return true;
    JSFunction& fun = callee->as<JSFunction>();
    if (!fun.hasBaseScript() || fun.baseScript()->scriptSource() != source) {
      return true;
    }
    functionStart = fun.baseScript()->toStringStart();
    if (functionStart > reader->length()) return true;
  }
  uint32_t line = frame->getLine();
  uint32_t column = frame->getColumn().toLimitedColumnNumber().oneOriginValue();
  if (field == Method::Column ||
      (field == Method::Position && line == source->startLine())) {
    if (IsDynamicScript(source) &&
        !AdjustDynamicColumn(cx, source, function, &column)) {
      return false;
    }
    if (field == Method::Column) {
      out.setNumber(column);
    } else {
      uint32_t start = source->startColumn().oneOriginValue();
      if (column >= start) out.setNumber(column - start);
    }
    return true;
  }
  if (reader->hasSourceType<char16_t>()) {
    return ReadSourceField<char16_t>(cx, source, reader, field, line, column,
                                    functionStart, out);
  }
  return ReadSourceField<mozilla::Utf8Unit>(cx, source, reader, field, line, column,
                                           functionStart, out);
}

// The frames of WebAssembly functions have fields of their own.
bool ReadWasmFrame(JSContext* cx, Handle<SavedFrame*> frame,
                   HandleObject instanceObject, Method field,
                   MutableHandleValue out, JSStringBuilder* stack) {
  const wasm::Instance& instance =
      instanceObject->as<WasmInstanceObject>().instance();
  const uint32_t index = frame->wasmFuncIndex();
  const uint32_t offset = frame->wasmBytecodeOffset();
  RootedString moduleName(cx), functionName(cx);
  out.setNull();
  switch (field) {
    case Method::This:
      out.setObject(*instanceObject);
      return cx->compartment()->wrap(cx, out);
    case Method::Function:
      out.setNumber(index);
      return true;
    case Method::FunctionName:
      if (!wasm::ChromiumNames(cx, instance.code(), index, &moduleName,
                               &functionName)) {
        return false;
      }
      if (functionName) out.setString(functionName);
      return true;
    case Method::FileName:
    case Method::ScriptName:
      out.setString(frame->getSource());
      return true;
    case Method::Line:
    case Method::EnclosingLine:
      out.setInt32(1);
      return true;
    case Method::Column:
      out.setNumber(offset + 1);
      return true;
    case Method::Position:
      out.setNumber(offset);
      return true;
    case Method::EnclosingColumn:
      out.setNumber(instance.codeTailMeta().funcDefRange(index).start);
      return true;
    case Method::ScriptHash:
      out.setString(cx->emptyString());
      return true;
    case Method::EvalOrigin:
      out.setUndefined();
      return true;
    case Method::TypeName:
    case Method::MethodName:
    case Method::PromiseIndex:
      return true;
    case Method::Toplevel:
    case Method::Eval:
    case Method::Native:
    case Method::Constructor:
    case Method::Async:
    case Method::PromiseAll:
      out.setBoolean(false);
      return true;
    case Method::String:
      break;
  }

  if (!wasm::ChromiumNames(cx, instance.code(), index, &moduleName,
                           &functionName)) {
    return false;
  }
  JSStringBuilder local(cx);
  JSStringBuilder& builder = stack ? *stack : local;
  const bool hasName = moduleName || functionName;
  char position[64];
  SprintfLiteral(position, ":wasm-function[%u]:0x%x%s", index, offset,
                 hasName ? ")" : "");
  if ((moduleName && !builder.append(moduleName)) ||
      (moduleName && functionName && !builder.append('.')) ||
      (functionName && !builder.append(functionName)) ||
      (hasName && !builder.append(" (")) ||
      !builder.append(frame->getSource()) ||
      !builder.append(position, strlen(position))) {
    return false;
  }
  if (!stack) {
    JSString* text = builder.finishString();
    if (!text) return false;
    out.setString(text);
  }
  return true;
}

// A formatted frame uses the same checked, rooted data as the individual
// CallSite accessors. A later getter may run in another realm or see a
// renamed function, so keep the data local to each read.
bool ReadFrame(JSContext* cx, HandleObject wrappedFrame, bool hide, Method method,
               MutableHandleValue out, JSStringBuilder* stack = nullptr) {
  MOZ_ASSERT_IF(stack, method == Method::String);
  RootedObject frameObject(cx, CheckedUnwrapStatic(wrappedFrame));
  if (!frameObject || !frameObject->is<SavedFrame>()) {
    ReportAccessDenied(cx); return false;
  }
  Rooted<SavedFrame*> frame(cx, &frameObject->as<SavedFrame>());
  out.setNull();
  if (!CanAccessNativeErrorStackFrame(cx, cx->realm()->principals(), frame)) {
    if (method == Method::This || method == Method::Function) out.setUndefined();
    return true;
  }
  RootedObject record(cx, frame->getNativeStackFrameData()), function(cx), source(cx);
  RootedValue receiver(cx, UndefinedValue());
  RootedValue scriptName(cx, UndefinedValue()), sourceURL(cx, UndefinedValue());
  RootedValue promiseIndex(cx, NullValue()), generatorName(cx, NullValue());
  NativePromiseCombinatorKind promiseKind = NativePromiseCombinatorKind::None;
  bool hasRecord = false;
  uint32_t flags = 0;
  if (record && (record = CheckedUnwrapStatic(record))) {
    JSAutoRealm ar(cx, record);
    auto& data = record->as<NativeStackFrameData>();
    hasRecord = true;
    function = data.getReservedSlot(NativeStackFrameData::Function).toObjectOrNull();
    source = data.getReservedSlot(NativeStackFrameData::SourceObject).toObjectOrNull();
    receiver = data.getReservedSlot(NativeStackFrameData::Receiver);
    flags = data.getReservedSlot(NativeStackFrameData::Flags).toInt32();
    scriptName = data.getReservedSlot(NativeStackFrameData::ScriptName);
    sourceURL = data.getReservedSlot(NativeStackFrameData::SourceURL);
    if (flags & NativeStackFrameData::PromiseCombinator) {
      promiseKind = NativePromiseCombinatorKind(
          data.getReservedSlot(NativeStackFrameData::BuiltinMetadata).toInt32());
      promiseIndex = data.getReservedSlot(NativeStackFrameData::PromiseIndex);
    } else if (flags & NativeStackFrameData::PublicBuiltin) {
      generatorName = data.getReservedSlot(NativeStackFrameData::BuiltinMetadata);
    }
  }
  if ((flags & NativeStackFrameData::Wasm) && receiver.isObject()) {
    RootedObject instance(cx, CheckedUnwrapStatic(&receiver.toObject()));
    if (instance && instance->is<WasmInstanceObject>()) {
      return ReadWasmFrame(cx, frame, instance, method, out, stack);
    }
  }
  if (!cx->compartment()->wrap(cx, &function) || !cx->compartment()->wrap(cx, &source) ||
      (!receiver.isMagic() && !cx->compartment()->wrap(cx, &receiver)) ||
      !cx->compartment()->wrap(cx, &scriptName) ||
      !cx->compartment()->wrap(cx, &sourceURL)) return false;
  bool async = frame->getAsyncCause() != nullptr || (flags & NativeStackFrameData::Async);
  bool eval = flags & NativeStackFrameData::Eval;
  bool constructing = flags & NativeStackFrameData::Constructing;
  auto readField = [&](Method field, MutableHandleValue value) -> bool {
    value.setNull();
    switch (field) {
      case Method::This:
        value.set(hide || receiver.isMagic() ? UndefinedValue() : receiver.get()); return true;
      case Method::Function:
        value.set(!hide && function ? ObjectValue(*function) : UndefinedValue()); return true;
      case Method::FunctionName:
        if (const char* label = InitializerName(function, receiver)) {
          JSString* name = JS_NewStringCopyZ(cx, label);
          if (!name) return false;
          value.setString(name);
          return true;
        }
        if (!FunctionName(cx, function, value, true)) return false;
        if (!function && value.isNull() && frame->getFunctionDisplayName())
          value.setString(frame->getFunctionDisplayName());
        if (value.isNull() && eval) value.setString(cx->names().eval);
        return true;
      case Method::TypeName:
        // Constructor frames are not method calls. Keep their real receiver for
        // getThis; do not expose its class through method-call type metadata.
        if (constructing) return true;
        if (generatorName.isString()) {
          value.set(generatorName);
          return cx->compartment()->wrap(cx, value);
        }
        if ((flags & NativeStackFrameData::CppBuiltin) && receiver.isObject() &&
            !UsesChromiumErrors(cx)) {
          RootedObject object(cx, CheckedUnwrapStatic(&receiver.toObject()));
          RootedValue tag(cx);
          if (object && object->is<NativeObject>()) {
            JSAutoRealm ar(cx, object);
            jsid key = PropertyKey::Symbol(cx->wellKnownSymbols().toStringTag);
            if (GetPropertyPure(cx, object, key, tag.address()) && tag.isString()) value.set(tag);
          }
          if (value.isString()) return cx->compartment()->wrap(cx, value);
        }
        return TypeName(cx, receiver, value);
      case Method::MethodName: return MethodName(cx, receiver, function, value);
      case Method::FileName:
        if (flags & NativeStackFrameData::PublicBuiltin) return true;
        if (hasRecord && !(flags & NativeStackFrameData::Wasm)) {
          value.set(scriptName); return true;
        }
        if (!eval && frame->getSource() && !frame->getSource()->empty())
          value.setString(frame->getSource());
        return true;
      case Method::ScriptName:
        if (flags & NativeStackFrameData::PublicBuiltin) return true;
        if (hasRecord && !(flags & NativeStackFrameData::Wasm)) {
          value.set(sourceURL.isString() ? sourceURL.get() : scriptName.get()); return true;
        }
        if (frame->getSource() && !frame->getSource()->empty()) value.setString(frame->getSource());
        return true;
      case Method::Line:
        if (flags & NativeStackFrameData::PublicBuiltin) return true;
        if (uint32_t line = frame->getLine()) {
          if (sourceURL.isString() && !eval && UsesChromiumErrors(cx)) {
            uint32_t column = 0;
            SubtractScriptStart(source, &line, &column);
          }
          value.setNumber(line);
        }
        return true;
      case Method::Column:
        if (flags & NativeStackFrameData::PublicBuiltin) return true;
        if (!frame->isWasm()) {
          uint32_t column = frame->getColumn().toLimitedColumnNumber().oneOriginValue();
          if (sourceURL.isString() && !eval && UsesChromiumErrors(cx)) {
            uint32_t line = frame->getLine();
            SubtractScriptStart(source, &line, &column);
          }
          if (column && eval && frame->getLine() == 1) {
            value.setNumber(column);
            return ReadCallSiteSource(cx, source, function, frame, flags,
                                      field, value);
          }
          if (column) value.setNumber(column);
        }
        return true;
      case Method::EnclosingLine:
      case Method::EnclosingColumn:
      case Method::Position:
      case Method::ScriptHash:
        return ReadCallSiteSource(cx, source, function, frame, flags, field, value);
      case Method::EvalOrigin:
        return eval ? EvalOrigin(cx, source, value) : (value.setUndefined(), true);
      case Method::Toplevel:
        value.setBoolean(receiver.isNullOrUndefined() ||
            (constructing && (flags & NativeStackFrameData::PublicBuiltin) &&
             UsesChromiumErrors(cx)) ||
            (flags & NativeStackFrameData::UninitializedReceiver) ||
            (!receiver.isMagic() && IsGlobalReceiver(receiver))); return true;
      case Method::Eval: value.setBoolean(eval); return true;
      case Method::Native:
        if (flags & NativeStackFrameData::PromiseCombinator) {
          value.setBoolean(source != nullptr); return true;
        }
        if (flags & NativeStackFrameData::CppBuiltin) {
          // No native-script source is attached to an ordinary C++ builtin.
          value.setBoolean(source != nullptr);
          return true;
        }
        if (function) {
          RootedObject actual(cx, CheckedUnwrapStatic(function));
          value.setBoolean(actual && actual->is<JSFunction>() &&
                         actual->as<JSFunction>().isNativeFun());
        } else value.setBoolean(false);
        return true;
      case Method::Constructor: value.setBoolean(constructing); return true;
      case Method::Async: value.setBoolean(async); return true;
      case Method::PromiseAll:
        value.setBoolean(async && promiseKind == NativePromiseCombinatorKind::All); return true;
      case Method::PromiseIndex:
        if (async && (flags & NativeStackFrameData::PromiseCombinator)) value.set(promiseIndex);
        return true;
      case Method::String: MOZ_CRASH("Not a CallSite field");
    }
    MOZ_CRASH("Unknown CallSite field");
  };
  if (method != Method::String) return readField(method, out);

  RootedValue name(cx);
  if (!readField(Method::FunctionName, &name)) return false;
  bool named = name.isString() && !name.toString()->empty();
  JSStringBuilder local(cx);
  JSStringBuilder& builder = stack ? *stack : local;
  if (async && !builder.append("async ")) return false;
  if (async && (flags & NativeStackFrameData::PromiseCombinator)) {
    // Formatting consumes the real retained factory/index record, not a
    // guessed function name or an invented Promise boundary.
    if (!builder.append("Promise.") ||
        !(named ? builder.append(name.toString()) : builder.append("<anonymous>")) ||
        !builder.append(" (index ") || !AppendNumber(builder, uint32_t(promiseIndex.toNumber())) ||
        !builder.append(')')) return false;
    if (stack) return true;
    out.setString(builder.finishString());
    return out.isString();
  }

  RootedValue file(cx), line(cx), column(cx), type(cx), methodName(cx),
      topLevel(cx), origin(cx);
  if (!readField(Method::ScriptName, &file) ||
      !readField(Method::Line, &line) ||
      !readField(Method::Column, &column) ||
      !readField(Method::Toplevel, &topLevel)) {
    return false;
  }
  bool methodCall = !constructing && !topLevel.toBoolean();
  bool label = constructing || methodCall || named;
  // Inferring a method name can walk an entire prototype chain. Only do
  // that work for labels that can actually use the result.
  if ((methodCall && !readField(Method::TypeName, &type)) ||
      ((methodCall || (constructing && !named)) &&
       !readField(Method::MethodName, &methodName)) ||
      (eval && !readField(Method::EvalOrigin, &origin))) {
    return false;
  }
  if (constructing && !builder.append("new ")) return false;
  Rooted<JSLinearString*> labelName(cx);
  if (UsesChromiumErrors(cx)) {
    if (methodName.isString() && methodName.toString()->empty()) {
      methodName.setNull();
    }
    // A script that has a name doesn't say where it comes from.
    if (file.isString()) {
      origin.setNull();
    }
  }
  if (methodCall && named) {
    labelName = name.toString()->ensureLinear(cx);
    if (!labelName) return false;
  }
  // Only a simple identifier needs a receiver prefix. A qualified path,
  // accessor or computed name already describes its receiver or key.
  bool isTyped = methodCall && type.isString() &&
                 (!labelName || IsIdentifier(labelName));
  if (isTyped && labelName && UsesChromiumErrors(cx)) {
    // Nor does one that is the type.
    Rooted<JSLinearString*> typeName(cx, type.toString()->ensureLinear(cx));
    if (!typeName) return false;
    isTyped = !EqualStrings(typeName, labelName);
  }
  if (isTyped &&
      (!builder.append(type.toString()) || !builder.append('.'))) return false;
  if (label) {
    if (named) {
      if (!builder.append(name.toString())) return false;
      if (methodCall && methodName.isString()) {
        Rooted<JSLinearString*> key(cx, methodName.toString()->ensureLinear(cx));
        if (!key) return false;
        bool same = EqualStrings(labelName, key);
        if (!same && labelName->length() > key->length()) {
          size_t start = labelName->length() - key->length();
          bool qualified = labelName->latin1OrTwoByteChar(start - 1) == '.';
          if (UsesChromiumErrors(cx)) {
            qualified |= labelName->latin1OrTwoByteChar(start - 1) == ' ';
          } else if (start == 4 && function) {
            JSObject* obj = CheckedUnwrapStatic(function);
            if (obj && obj->is<JSFunction>()) {
              JSFunction& fun = obj->as<JSFunction>();
              qualified |= (fun.isGetter() || fun.isSetter()) &&
                           labelName->latin1OrTwoByteChar(start - 1) == ' ';
            }
          }
          same = qualified && HasSubstringAt(labelName, key, start);
        }
        if (!same && (!builder.append(" [as ") || !builder.append(key) ||
                      !builder.append(']'))) return false;
      }
    } else if (!(methodName.isString() ? builder.append(methodName.toString())
                                      : builder.append("<anonymous>"))) return false;
    if (!builder.append(" (")) return false;
  }
  // The origin comes from the captured source's introduction metadata, not
  // from a guessed URL or an authored function display-name string.
  if (eval && origin.isString() &&
      (!builder.append(origin.toString()) || !builder.append(", "))) return false;
  // V8 doesn't show an empty name, which is that of an inline script that isn't
  // in the source of a document.
  const bool hasFile = file.isString() && (!UsesChromiumErrors(cx) ||
                                           !file.toString()->empty());
  if (!(hasFile ? builder.append(file.toString())
                : builder.append("<anonymous>"))) return false;
  if (line.isNumber() && (!builder.append(':') ||
      !AppendNumber(builder, uint32_t(line.toNumber())))) return false;
  if (column.isNumber() && (!builder.append(':') ||
      !AppendNumber(builder, uint32_t(column.toNumber())))) return false;
  if (label && !builder.append(')')) return false;
  if (stack) return true;
  RootedString text(cx, builder.finishString());
  if (!text) return false;
  out.setString(text);
  return true;
}
bool DispatchImpl(JSContext* cx, unsigned argc, Value* vp, Method method) {
  CallArgs args = CallArgsFromVp(argc, vp);
  RootedObject object(cx, args.thisv().isObject()
      ? CheckedUnwrapStatic(&args.thisv().toObject()) : nullptr);
  if (!object || !object->is<NativeCallSite>()) {
    JS_ReportErrorNumberASCII(cx, GetErrorMessage, nullptr,
        JSMSG_INCOMPATIBLE_PROTO, "CallSite", "method", "receiver");
    return false;
  }
  Rooted<NativeCallSite*> site(cx, &object->as<NativeCallSite>());
  RootedObject frame(cx, &site->getReservedSlot(NativeCallSite::Frame).toObject());
  bool hide = site->getReservedSlot(NativeCallSite::HideObjects).toBoolean();
  RootedValue result(cx);
  if (!ReadFrame(cx, frame, hide, method, &result) ||
      !cx->compartment()->wrap(cx, &result)) return false;
  args.rval().set(result);
  return true;
}
bool Dispatch(JSContext* cx, unsigned argc, Value* vp, Method method) {
  bool success = DispatchImpl(cx, argc, vp, method);
  CallArgs args = CallArgsFromVp(argc, vp);
  TraceNativeStackOutcome(unsigned(method) + 1, success,
      success ? args.rval().get() : UndefinedValue());
  return success;
}
#define CALLSITE_METHOD(name, kind) \
  bool name(JSContext* cx, unsigned argc, Value* vp) { \
    return Dispatch(cx, argc, vp, Method::kind); \
  }
CALLSITE_METHOD(getThis, This)
CALLSITE_METHOD(getFunction, Function)
CALLSITE_METHOD(getFunctionName, FunctionName)
CALLSITE_METHOD(getTypeName, TypeName)
CALLSITE_METHOD(getMethodName, MethodName)
CALLSITE_METHOD(getFileName, FileName)
CALLSITE_METHOD(getScriptNameOrSourceURL, ScriptName)
CALLSITE_METHOD(getLineNumber, Line)
CALLSITE_METHOD(getColumnNumber, Column)
CALLSITE_METHOD(getEnclosingLineNumber, EnclosingLine)
CALLSITE_METHOD(getEnclosingColumnNumber, EnclosingColumn)
CALLSITE_METHOD(getPosition, Position)
CALLSITE_METHOD(getScriptHash, ScriptHash)
CALLSITE_METHOD(getEvalOrigin, EvalOrigin)
CALLSITE_METHOD(isToplevel, Toplevel)
CALLSITE_METHOD(isEval, Eval)
CALLSITE_METHOD(isNative, Native)
CALLSITE_METHOD(isConstructor, Constructor)
CALLSITE_METHOD(isAsync, Async)
CALLSITE_METHOD(isPromiseAll, PromiseAll)
CALLSITE_METHOD(getPromiseIndex, PromiseIndex)
CALLSITE_METHOD(toString, String)
#undef CALLSITE_METHOD
const JSFunctionSpec methods[] = {
    JS_FN("getThis", getThis, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("getFunction", getFunction, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("getFunctionName", getFunctionName, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("getTypeName", getTypeName, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("getMethodName", getMethodName, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("getFileName", getFileName, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("getScriptNameOrSourceURL", getScriptNameOrSourceURL, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("getLineNumber", getLineNumber, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("getColumnNumber", getColumnNumber, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("getEnclosingLineNumber", getEnclosingLineNumber, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("getEnclosingColumnNumber", getEnclosingColumnNumber, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("getPosition", getPosition, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("getScriptHash", getScriptHash, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("getEvalOrigin", getEvalOrigin, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("isToplevel", isToplevel, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("isEval", isEval, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("isNative", isNative, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("isConstructor", isConstructor, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("isAsync", isAsync, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("isPromiseAll", isPromiseAll, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("getPromiseIndex", getPromiseIndex, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("toString", toString, 0, JSPROP_READONLY | JSPROP_PERMANENT), JS_FS_END};

// Only the native stack walker can create a CallSite with a live frame.
bool CallSiteConstructor(JSContext* cx, unsigned argc, Value* vp) {
  JS_ReportErrorASCII(cx, "Not supported");
  return false;
}

// Preserve the same frame visibility and strict-mode boundaries for the
// default formatter and a custom Error.prepareStackTrace hook.
template <typename Visitor>
bool VisitNativeFrames(JSContext* cx, HandleObject stack, Visitor&& visit) {
  RootedObject actual(cx, stack ? CheckedUnwrapStatic(stack) : nullptr);
  if (stack && !actual) { ReportAccessDenied(cx); return false; }
  Rooted<SavedFrame*> top(cx, actual ? &actual->as<SavedFrame>() : nullptr);
  bool hideObjects = false;
  if (!top) return true;
  for (Handle<SavedFrame*> frame : SavedFrame::RootedRange(cx, top)) {
    if (!CanAccessNativeErrorStackFrame(cx, cx->realm()->principals(), frame)) continue;
    RootedObject record(cx, frame->getNativeStackFrameData());
    bool promiseCombinator = false;
    if (record && (record = CheckedUnwrapStatic(record))) {
      JSAutoRealm ar(cx, record);
      hideObjects |= record->as<NativeStackFrameData>().hasFlag(NativeStackFrameData::Strict);
      promiseCombinator = record->as<NativeStackFrameData>().hasFlag(NativeStackFrameData::PromiseCombinator);
    }
    RootedObject wrappedFrame(cx, frame);
    if (!cx->compartment()->wrap(cx, &wrappedFrame)) return false;
    // Promise combinators retain their own factory identity.
    if (!visit(wrappedFrame, hideObjects && !promiseCombinator)) return false;
  }
  return true;
}

}  // namespace

bool js::BuildNativeCallSites(JSContext* cx, HandleObject stack, MutableHandleObject out) {
  RootedValueVector values(cx);
  auto& global = cx->global()->data();
  if (!global.nativeCallSitePrototype) {
    Rooted<PlainObject*> prototype(cx, NewPlainObject(cx));
    if (!prototype) return false;
    RootedFunction constructor(cx, JS_NewFunction(
        cx, CallSiteConstructor, 0, JSFUN_CONSTRUCTOR, "CallSite"));
    if (!constructor ||
        !LinkConstructorAndPrototype(cx, constructor, prototype) ||
        !JS_DefineFunctions(cx, prototype, methods)) {
      return false;
    }
    global.nativeCallSitePrototype = prototype;
  }
  RootedObject prototype(cx, global.nativeCallSitePrototype);
  auto addSite = [&](HandleObject frame, bool hide) {
    Rooted<NativeCallSite*> site(cx, NewObjectWithGivenProto<NativeCallSite>(cx, prototype));
    if (!site) return false;
    site->initReservedSlot(NativeCallSite::Frame, ObjectValue(*frame));
    site->initReservedSlot(NativeCallSite::HideObjects, BooleanValue(hide));
    return values.append(ObjectValue(*site));
  };
  if (!VisitNativeFrames(cx, stack, addSite)) return false;
  out.set(NewDenseCopiedArray(cx, values.length(), values.begin()));
  return bool(out);
}

bool js::NativeScriptFrame::isSameScript(const NativeScriptFrame& other) const {
  // WebAssembly modules have no source.
  return sourceId == other.sourceId &&
         (sourceId || EqualStrings(&url->asLinear(), &other.url->asLinear()));
}

bool js::ReadNativeScriptFrame(JSContext* cx, HandleObject stack,
                               NativeScriptFrame* result) {
  auto visit = [&](HandleObject frame, bool hide) {
    if (result->found) {
      return true;
    }
    RootedObject object(cx, CheckedUnwrapStatic(frame));
    RootedObject record(cx, object->as<SavedFrame>().getNativeStackFrameData());
    if (record && (record = CheckedUnwrapStatic(record))) {
      auto& data = record->as<NativeStackFrameData>();
      if (data.hasFlag(NativeStackFrameData::PublicBuiltin) ||
          data.hasFlag(NativeStackFrameData::SelfHosted) ||
          data.hasFlag(NativeStackFrameData::StackTransparent) ||
          data.hasFlag(NativeStackFrameData::Async)) {
        return true;
      }
    }
    RootedValue url(cx), line(cx), column(cx);
    if (!ReadFrame(cx, frame, true, Method::ScriptName, &url) ||
        !ReadFrame(cx, frame, true, Method::Line, &line) ||
        !ReadFrame(cx, frame, true, Method::Column, &column)) {
      return false;
    }
    result->url = url.isString() ? url.toString() : cx->emptyString();
    if (!result->url->ensureLinear(cx)) {
      return false;
    }
    result->sourceId = object->as<SavedFrame>().getSourceId();
    result->line = line.isNumber() ? line.toNumber() : 0;
    result->column = column.isNumber() ? column.toNumber() : 0;
    result->found = true;
    return true;
  };
  return VisitNativeFrames(cx, stack, visit);
}

bool js::FormatNativeErrorStack(JSContext* cx, HandleObject stack,
                                HandleString header, MutableHandleString out) {
  // Only a custom formatter needs the array of CallSite objects. Keep
  // the header and all frame text in one builder on the default path.
  JSStringBuilder builder(cx);
  if (!builder.append(header)) return false;
  auto appendFrame = [&](HandleObject frame, bool hide) {
    RootedValue ignored(cx);
    return builder.append("\n    at ") &&
           ReadFrame(cx, frame, hide, Method::String, &ignored, &builder);
  };
  if (!VisitNativeFrames(cx, stack, appendFrame)) return false;
  out.set(builder.finishString());
  return bool(out);
}
