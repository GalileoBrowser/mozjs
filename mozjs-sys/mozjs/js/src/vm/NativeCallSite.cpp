/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "vm/NativeCallSite.h"
#include <cstring>
#include "jsapi.h"
#include "jsnum.h"
#include "builtin/Array.h"
#include "js/CallArgs.h"
#include "js/Conversions.h"
#include "js/PropertySpec.h"
#include "js/String.h"
#include "js/Wrapper.h"
#include "js/friend/StackLimits.h"
#include "js/friend/WindowProxy.h"
#include "proxy/Proxy.h"
#include "util/StringBuilder.h"
#include "vm/GlobalObject.h"
#include "vm/ArrayObject.h"
#include "vm/JSFunction.h"
#include "vm/JSScript.h"
#include "vm/NativeObject.h"
#include "vm/Compartment.h"
#include "vm/NativeStackFrameData.h"
#include "vm/NativeFunctionDebugName.h"
#include "vm/NativeBuiltinMetadata.h"
#include "vm/NativeStackTraceDiagnostic.h"
#include "vm/PlainObject.h"
#include "vm/SavedFrame.h"
#include "vm/SavedStacks.h"
#include "vm/Shape.h"
#include "vm/JSContext-inl.h"
#include "vm/JSObject-inl.h"
#include "vm/JSScript-inl.h"
#include "vm/ObjectOperations-inl.h"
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
  PromiseAll, PromiseIndex, String
};

// Native pure reads never invoke authored name getters or proxy traps.
bool FunctionName(JSContext* cx, HandleObject function, MutableHandleValue out,
                  bool stackFrame = false) {
  out.setNull();
  if (!function) return true;
  RootedObject actual(cx, CheckedUnwrapStatic(function));
  if (!actual || !actual->is<JSFunction>()) return true;
  RootedValue name(cx);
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
        name = atom && !atom->empty() ? StringValue(atom) : NullValue();
      }
    }
    if (name.isString() && name.toString()->empty()) name.setNull();
  }
  if (!cx->compartment()->wrap(cx, &name)) return false;
  out.set(name);
  return true;
}
bool IsGlobalReceiver(HandleValue receiver) {
  if (!receiver.isObject()) return false;
  JSObject* actual = CheckedUnwrapStatic(&receiver.toObject());
  return actual && (actual->is<GlobalObject>() || js::IsWindowProxy(actual));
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
    if (!FunctionName(cx, actual, out)) return false;
    if (out.isString()) return true;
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
bool MethodName(JSContext* cx, HandleValue receiver, HandleObject function,
                MutableHandleValue out) {
  out.setNull();
  if (!function || receiver.isNullOrUndefined() || receiver.isMagic()) return true;
  RootedObject object(cx, ToObject(cx, receiver));
  RootedObject actualFunction(cx, CheckedUnwrapStatic(function));
  if (!object) return false;
  if (!actualFunction) return true;
  object = CheckedUnwrapStatic(object);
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
      if (intro && intro->function() &&
          !intro->function()->getDisplayAtom(cx, &name)) return false;
      JSStringBuilder builder(cx);
      if (!builder.append("eval at ") ||
          !(name ? builder.append(name) : builder.append("<anonymous>"))) return false;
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
              if (!builder.append(':') || !AppendNumber(builder, line) ||
                  !builder.append(':') ||
                  !AppendNumber(builder, column.oneOriginValue())) return false;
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
  RootedValue promiseIndex(cx, NullValue());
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
      promiseKind = NativePromiseCombinatorKind(data.getReservedSlot(NativeStackFrameData::PromiseKind).toInt32());
      promiseIndex = data.getReservedSlot(NativeStackFrameData::PromiseIndex);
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
        if (!FunctionName(cx, function, value, true)) return false;
        if (!function && value.isNull() && frame->getFunctionDisplayName())
          value.setString(frame->getFunctionDisplayName());
        if (value.isNull() && eval) value.setString(cx->names().eval);
        return true;
      case Method::TypeName:
        // Constructor frames are not method calls. Keep their real receiver for
        // getThis; do not expose its class through method-call type metadata.
        if (constructing) return true;
        if ((flags & NativeStackFrameData::CppBuiltin) && receiver.isObject()) {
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
        if (frame->getLine()) value.setNumber(frame->getLine());
        return true;
      case Method::Column:
        if (flags & NativeStackFrameData::PublicBuiltin) return true;
        if (!frame->isWasm()) {
          uint32_t column = frame->getColumn().toLimitedColumnNumber().oneOriginValue();
          if (column) value.setNumber(column);
        }
        return true;
      case Method::EvalOrigin:
        return eval ? EvalOrigin(cx, source, value) : (value.setUndefined(), true);
      case Method::Toplevel:
        value.setBoolean(receiver.isNullOrUndefined() ||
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
  if (methodCall && type.isString() &&
      (!builder.append(type.toString()) || !builder.append('.'))) return false;
  if (label) {
    if (named) {
      if (!builder.append(name.toString())) return false;
      if (methodCall && methodName.isString()) {
        RootedString a(cx, name.toString()), b(cx, methodName.toString());
        bool equal;
        if (!EqualStrings(cx, a, b, &equal)) return false;
        if (!equal && (!builder.append(" [as ") || !builder.append(b) ||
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
  if (!(file.isString() ? builder.append(file.toString())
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
    JS_FN("getEvalOrigin", getEvalOrigin, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("isToplevel", isToplevel, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("isEval", isEval, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("isNative", isNative, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("isConstructor", isConstructor, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("isAsync", isAsync, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("isPromiseAll", isPromiseAll, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("getPromiseIndex", getPromiseIndex, 0, JSPROP_READONLY | JSPROP_PERMANENT),
    JS_FN("toString", toString, 0, JSPROP_READONLY | JSPROP_PERMANENT), JS_FS_END};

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
    if (!prototype || !JS_DefineFunctions(cx, prototype, methods)) return false;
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
