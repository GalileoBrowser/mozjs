/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#include "vm/NativeErrorStack.h"
#include <cstring>
#include "builtin/SelfHostingDefines.h"

#include "jsapi.h"
#include "js/CallArgs.h"
#include "js/CallAndConstruct.h"
#include "js/Conversions.h"
#include "js/Realm.h"
#include "js/Stack.h"
#include "js/String.h"
#include "js/Wrapper.h"
#include "util/StringBuilder.h"
#include "vm/GlobalObject.h"
#include "vm/ErrorObject.h"
#include "vm/JSFunction.h"
#include "vm/NativeObject.h"
#include "vm/EnvironmentObject.h"
#include "vm/FrameIter.h"
#include "vm/Interpreter.h"
#include "vm/JSScript.h"
#include "vm/NativeStackFrameData.h"
#include "vm/NativeInvocation.h"
#include "vm/NativePromiseStack.h"
#include "vm/GeneratorObject.h"
#include "vm/NativeCallSite.h"
#include "vm/NativeFunctionDebugName.h"
#include "vm/NativeStackTraceDiagnostic.h"
#include "vm/SavedFrame.h"
#include "vm/SavedStacks.h"
#include "vm/SelfHosting.h"

#include "vm/JSContext-inl.h"
#include "vm/JSObject-inl.h"
#include "vm/ObjectOperations-inl.h"
#include "vm/Realm-inl.h"
#include "vm/FrameIter-inl.h"
#include "builtin/RegExp.h"
#include "vm/AsyncIteration.h"
#include "vm/NativeBuiltinMetadata.h"
#include "wasm/WasmInstance.h"

using namespace js;

const JSClass NativeStackFrameData::class_ = {
    "NativeStackFrameData",
    JSCLASS_HAS_RESERVED_SLOTS(NativeStackFrameData::SlotCount)};

// What a sloppy function gets for a receiver that is null or undefined.
static void DefaultReceiver(JSContext* cx, FrameIter& iter,
                            MutableHandleValue receiver) {
  if (iter.realm()->creationOptions().chromiumProfile()) {
    // Always the global, also in the scope of an event handler's element.
    receiver.setObject(*iter.realm()
                            ->maybeGlobal()
                            ->lexicalEnvironment()
                            .thisObject());
    return;
  }
  RootedObject environment(cx, iter.abstractFramePtr().environmentChain());
  GetNonSyntacticGlobalThis(cx, environment, receiver);
}

// Shared by ordinary frame capture and async suspension: retain the actual
// invocation binding, including its already-initialized boxed sloppy receiver.
// No authored getter, source-name inspection, or guessed receiver is involved.
static bool CaptureNativeFrameReceiver(JSContext* cx, FrameIter& iter,
                                      MutableHandleValue receiver) {
  MOZ_ASSERT(iter.isFunctionFrame());
  AutoRealmUnchecked ar(cx, iter.realm());
  if (iter.isIon() && !iter.ensureHasRematerializedFrame(cx)) return false;
  RootedFunction callee(cx, iter.callee(cx));
  if (!callee) return false;
  MOZ_ASSERT(iter.hasUsableAbstractFramePtr());
  if ((callee->isGenerator() || callee->isAsync()) &&
      iter.realm()->creationOptions().chromiumProfile()) {
    // A frame that was resumed doesn't have it, but the generator does.
    AbstractGeneratorObject* generator =
        GetGeneratorObjectForFrame(cx, iter.abstractFramePtr());
    if (generator && !generator->receiver().isMagic()) {
      receiver.set(generator->receiver());
      if (!iter.script()->strict() && !receiver.isObject()) {
        if (receiver.isNullOrUndefined()) {
          DefaultReceiver(cx, iter, receiver);
        } else {
          JSObject* boxed = BoxNonStrictThis(cx, receiver);
          if (!boxed) return false;
          receiver.setObject(*boxed);
        }
      }
      return true;
    }
  }
  if (!callee->hasLexicalThis()) {
    if (!GetThisValueForDebuggerFrameMaybeOptimizedOut(
            cx, iter.abstractFramePtr(), iter.pc(), receiver)) {
      return false;
    }
    // The variable for |this| may be gone from optimized code, but not the
    // argument.
    if (receiver.isMagic() && receiver.whyMagic() == JS_OPTIMIZED_OUT &&
        iter.realm()->creationOptions().chromiumProfile() &&
        !callee->isDerivedClassConstructor()) {
      const Value& argument = iter.abstractFramePtr().thisArgument();
      if (argument.isObject() || iter.script()->strict()) {
        receiver.set(argument);
      }
    }
    return true;
  }
  // CallSite's arrow receiver is invocation state, not an evaluation of the
  // arrow's lexical this expression. Initialize the real slot once, preserving
  // boxed identity across suspension and repeated captures.
  receiver.set(iter.thisArgument(cx));
  if (!iter.script()->strict() && !receiver.isObject() && !receiver.isMagic()) {
    AbstractFramePtr frame = iter.abstractFramePtr();
    if (receiver.isNullOrUndefined()) {
      DefaultReceiver(cx, iter, receiver);
    } else {
      RootedObject boxed(cx, BoxNonStrictThis(cx, receiver));
      if (!boxed) return false;
      receiver.setObject(*boxed);
    }
    frame.thisArgument() = receiver.get();
  }
  return true;
}

bool NativeStackFrameData::isEvalSource(ScriptSource* source) {
  return source && source->hasIntroductionType() &&
         isEvalIntroduction(source->introductionType());
}

bool NativeStackFrameData::isEvalIntroduction(const char* kind) {
  return kind && (strcmp(kind, "eval") == 0 || strcmp(kind, "Function") == 0 ||
                  strcmp(kind, "AsyncFunction") == 0 ||
                  strcmp(kind, "GeneratorFunction") == 0 ||
                  strcmp(kind, "AsyncGenerator") == 0);
}

// A generator clears its callee when it closes. Save its actual function
// name while the stack is live, without inspecting public properties.
static void CaptureGeneratorName(NativeStackFrameData* record,
                                 const Value& receiver) {
  if (receiver.isObject() &&
      receiver.toObject().is<AsyncGeneratorObject>() &&
      receiver.toObject().nonCCWRealm()->creationOptions().chromiumProfile()) {
    JSFunction* callee =
        receiver.toObject().as<AsyncGeneratorObject>().maybeCallee();
    JSAtom* name = callee && !HasNativeIntrinsicFunctionName(callee)
                       ? callee->fullDisplayAtom()
                       : nullptr;
    if (name && !name->empty()) {
      record->initReservedSlot(NativeStackFrameData::BuiltinMetadata,
                               StringValue(name));
    }
    return;
  }
  if (!receiver.isObject() || !receiver.toObject().is<GeneratorObject>()) return;
  auto& generator = receiver.toObject().as<GeneratorObject>();
  if (generator.isClosed() || !generator.isRunning()) return;
  JSFunction& callee = generator.callee();
  // V8 names what created an object as it names the function in a frame.
  JSAtom* name = !callee.realm()->creationOptions().chromiumProfile()
                     ? callee.fullExplicitOrInferredName()
                 : HasNativeIntrinsicFunctionName(&callee)
                     ? nullptr
                     : callee.fullDisplayAtom();
  if (name && !name->empty()) {
    record->initReservedSlot(NativeStackFrameData::BuiltinMetadata,
                             StringValue(name));
  }
}

// Some functions of this engine are part of another in V8, where only that one
// has a frame.
static bool IsHiddenBuiltin(JSContext* cx, const FrameIter& iter,
                            HandleFunction callee, HandleValue receiver) {
  PropertyName* name = GetClonedSelfHostedFunctionName(callee);
  if (!name) {
    return false;
  }
  if (StringEqualsLiteral(name, "Reflect_construct")) {
    return true;
  }
  if (StringEqualsLiteral(name, "GeneratorNext")) {
    // The helpers of iterators.
    return receiver.isObject() && receiver.toObject().is<GeneratorObject>() &&
           receiver.toObject().as<GeneratorObject>().isRunning() &&
           receiver.toObject()
               .as<GeneratorObject>()
               .callee()
               .isSelfHostedBuiltin();
  }
  const bool isRegExpMethod = StringEqualsLiteral(name, "RegExpReplace") ||
                              StringEqualsLiteral(name, "RegExpSplit") ||
                              StringEqualsLiteral(name, "RegExpMatch") ||
                              StringEqualsLiteral(name, "RegExpMatchAll") ||
                              StringEqualsLiteral(name, "RegExpSearch");
  if (!isRegExpMethod &&
      !StringEqualsLiteral(name, "ObjectGetOwnPropertyDescriptor")) {
    return false;
  }
  // They are called by another builtin, for a regular expression that is like
  // any other.
  if (isRegExpMethod && (!receiver.isObject() ||
                         !IsOptimizableRegExpObject(&receiver.toObject(), cx))) {
    return false;
  }
  FrameIter caller(cx);
  while (!caller.done() &&
         (caller.rawFramePtr() != iter.rawFramePtr() ||
          caller.logicalInlineFrameNo() != iter.logicalInlineFrameNo())) {
    ++caller;
  }
  if (!caller.done()) {
    ++caller;
  }
  return !caller.done() && caller.isFunctionFrame() &&
         caller.callee(cx)->isSelfHostedBuiltin();
}

bool NativeStackFrameData::isSkippedConstructor(JSContext* cx,
                                                const FrameIter& iter) {
  if (!iter.isFunctionFrame() || !iter.hasScript() || !iter.isConstructing()) {
    return false;
  }
  JSScript* script = iter.script();
  if (!script->isDerivedClassConstructor() ||
      !script->immutableFlags().hasFlag(
          JSScript::ImmutableFlags::IsSyntheticFunction)) {
    return false;
  }
  if (script->useMemberInitializers()) {
    const MemberInitializers& members = script->getMemberInitializers();
    if (members.hasPrivateBrand || members.numMemberInitializers) {
      return false;
    }
  }
  FrameIter caller(cx);
  while (!caller.done() &&
         (caller.rawFramePtr() != iter.rawFramePtr() ||
          caller.logicalInlineFrameNo() != iter.logicalInlineFrameNo())) {
    ++caller;
  }
  if (!caller.done()) {
    ++caller;
  }
  if (caller.done() || !caller.isFunctionFrame() || !caller.hasScript() ||
      !caller.script()->isDerivedClassConstructor()) {
    return false;
  }
  const JSOp op = JSOp(*caller.pc());
  return op == JSOp::SuperCall || op == JSOp::SpreadSuperCall;
}

bool NativeStackFrameData::captureInnerHasOwn(JSContext* cx, FrameIter& iter,
                                              HandleObject record,
                                              MutableHandleObject result) {
  if (!iter.isFunctionFrame() || !iter.callee(cx)->isSelfHostedBuiltin() ||
      !iter.numActualArgs()) {
    return true;
  }
  PropertyName* name = GetClonedSelfHostedFunctionName(iter.callee(cx));
  if (!name || !StringEqualsLiteral(name, "ObjectHasOwn")) {
    return true;
  }
  RootedValue object(cx, UndefinedValue());
  if (iter.hasUsableAbstractFramePtr()) {
    object = iter.abstractFramePtr().unaliasedActual(0, DONT_CHECK_ALIASING);
  }
  if (object.isNullOrUndefined() || object.isMagic()) {
    return true;
  }
  Rooted<NativeStackFrameData*> from(cx, &record->as<NativeStackFrameData>());
  Rooted<NativeStackFrameData*> inner(
      cx, NewObjectWithGivenProto<NativeStackFrameData>(cx, nullptr));
  if (!inner || !cx->compartment()->wrap(cx, &object)) {
    return false;
  }
  for (uint32_t slot = 0; slot < SlotCount; slot++) {
    inner->initReservedSlot(
        slot, slot == Receiver ? object.get() : from->getReservedSlot(slot));
  }
  result.set(inner);
  return true;
}

bool NativeStackFrameData::capture(JSContext* cx, FrameIter& iter,
                                   Handle<JSAtom*> locationSource,
                                   MutableHandleObject result) {
  // Record identity must survive moving GC, and must not be shared merely
  // because a later invocation has the same source location and display name.
  SavedStacks::AutoReentrancyGuard guard(cx->realm()->savedStacks());
  RootedObject function(cx), source(cx);
  RootedValue receiver(cx, UndefinedValue());
  RootedValue scriptName(cx, UndefinedValue()), sourceURL(cx, UndefinedValue());
  uint32_t flags = 0;
  {
    AutoRealmUnchecked ar(cx, iter.realm());
    if (iter.isWasm()) {
      flags |= Wasm;
      wasm::Instance* instance = iter.wasmInstance();
      if (iter.realm()->creationOptions().chromiumProfile() &&
          !instance->isAsmJS()) {
        // An imported function that is exported again has no frame.
        if (instance->codeMeta().isSelfHostedModule() ||
            iter.wasmFuncIndex() < instance->codeMeta().numFuncImports) {
          flags |= StackTransparent;
        }
        receiver.setObject(*instance->object());
      }
    } else {
      if (iter.isIon() && !iter.ensureHasRematerializedFrame(cx)) {
        return false;
      }
      source = iter.script()->sourceObject();
      if (iter.script()->strict()) {
        flags |= Strict;
      }
      if (iter.script()->isStackTransparent() ||
          (iter.realm()->creationOptions().chromiumProfile() &&
           isSkippedConstructor(cx, iter))) {
        flags |= StackTransparent;
      }
      ScriptSource* scriptSource = iter.script()->scriptSource();
      if (iter.isEvalFrame() || iter.script()->isForEval() ||
          isEvalSource(scriptSource)) {
        flags |= Eval;
      }
      // An introduced script has no original requested file name. Its derived
      // SpiderMonkey debugger location is not that name. Capture the distinct
      // compiler source-name and annotation fields while the source is live.
      if (!(flags & Eval) && scriptSource->filename()) {
        // getLocation already interned the filename, unless the source
        // carries a display URL. Keep both values distinct in that case.
        if (scriptSource->hasDisplayURL()) {
          const char* filename = scriptSource->filename();
          RootedString name(cx, JS_NewStringCopyUTF8Z(
              cx, JS::ConstUTF8CharsZ(filename, std::strlen(filename))));
          if (!name) return false;
          scriptName.setString(name);
        } else {
          scriptName.setString(locationSource);
        }
      }
      if (scriptSource->hasDisplayURL()) {
        sourceURL.setString(locationSource);
      }
      if (iter.isModuleFrame()) {
        flags |= Module;
      }
      if (iter.isFunctionFrame()) {
        // A template may belong to another invocation of a closure. Retain the
        // actual rematerialized callee rather than its display-name template.
        RootedFunction callee(cx, iter.callee(cx));
        if (!callee) {
          return false;
        }
        function = callee;
        flags |= HasFunction;
        if (callee->isSelfHostedBuiltin()) {
          flags |= SelfHosted;
          if (callee->isExtended()) {
            const Value& registered = callee->getExtendedSlot(PUBLIC_SELF_HOSTED_FUNCTION_SLOT);
            if (registered.isBoolean() && registered.toBoolean()) {
              flags |= PublicBuiltin;
            }
          } else if (iter.realm()->creationOptions().chromiumProfile() &&
                     (NativeBuiltinFunctionRole(callee) & PublicNativeBuiltin)) {
            flags |= PublicBuiltin;
          }
        }
        if (iter.isConstructing()) {
          flags |= Constructing;
        }
        if (!CaptureNativeFrameReceiver(cx, iter, &receiver)) return false;
        if ((flags & PublicBuiltin) &&
            iter.realm()->creationOptions().chromiumProfile() &&
            IsHiddenBuiltin(cx, iter, callee, receiver)) {
          flags &= ~PublicBuiltin;
        }
      } else if (iter.realm()->creationOptions().chromiumProfile()) {
        // V8 calls code that isn't in a function on the global object.
        if (!iter.isModuleFrame()) {
          DefaultReceiver(cx, iter, &receiver);
        }
      } else if (!iter.isModuleFrame()) {
        MOZ_ASSERT(iter.hasUsableAbstractFramePtr());
        RootedObject environment(cx, iter.abstractFramePtr().environmentChain());
        GetNonSyntacticGlobalThis(cx, environment, &receiver);
      }
    }
  }
  // Keep genuinely unavailable/rematerialization values distinguishable from
  // a real undefined receiver. No public getter may return an engine MagicValue.
  flags |= receiverFlags(receiver);
  if (!cx->compartment()->wrap(cx, &function) ||
      !cx->compartment()->wrap(cx, &source) ||
      (!receiver.isMagic() && !cx->compartment()->wrap(cx, &receiver)) ||
      !cx->compartment()->wrap(cx, &scriptName) ||
      !cx->compartment()->wrap(cx, &sourceURL)) {
    return false;
  }
  Rooted<NativeStackFrameData*> record(
      cx, NewObjectWithGivenProto<NativeStackFrameData>(cx, nullptr));
  if (!record) {
    return false;
  }
  record->initReservedSlot(Function, ObjectOrNullValue(function));
  record->initReservedSlot(Receiver, receiver);
  record->initReservedSlot(SourceObject, ObjectOrNullValue(source));
  record->initReservedSlot(Flags, Int32Value(flags));
  record->initReservedSlot(ScriptName, scriptName);
  record->initReservedSlot(SourceURL, sourceURL);
  if (flags & PublicBuiltin) CaptureGeneratorName(record, receiver);
  result.set(record);
  return true;
}

bool NativeStackFrameData::captureBuiltin(JSContext* cx,
                                          MutableHandleObject result) {
  SavedStacks::AutoReentrancyGuard guard(cx->realm()->savedStacks());
  auto* record = NewObjectWithGivenProto<NativeStackFrameData>(cx, nullptr);
  if (!record) {
    return false;
  }
  record->initReservedSlot(Function, NullValue());
  record->initReservedSlot(Receiver, UndefinedValue());
  record->initReservedSlot(SourceObject, NullValue());
  record->initReservedSlot(Flags, Int32Value(PublicBuiltin | CppBuiltin));
  record->initReservedSlot(ScriptName, NullValue());
  record->initReservedSlot(SourceURL, NullValue());
  result.set(record);
  return true;
}

bool NativeStackFrameData::captureNative(JSContext* cx, const NativeInvocationSnapshot& invocation,
                                        MutableHandleObject result) {
  SavedStacks::AutoReentrancyGuard guard(cx->realm()->savedStacks());
  RootedObject function(cx, invocation.callee);
  RootedValue receiver(cx, invocation.receiver);
  uint32_t flags = HasFunction | PublicBuiltin | CppBuiltin | Strict;
  if (invocation.constructing) flags |= Constructing;
  if (receiver.isMagic()) flags |= ReceiverUnavailable;
  if (!cx->compartment()->wrap(cx, &function) ||
      (!receiver.isMagic() && !cx->compartment()->wrap(cx, &receiver))) return false;
  Rooted<NativeStackFrameData*> record(cx, NewObjectWithGivenProto<NativeStackFrameData>(cx, nullptr));
  if (!record) return false;
  record->initReservedSlot(Function, ObjectOrNullValue(function));
  record->initReservedSlot(Receiver, receiver);
  // An ordinary C++ builtin has no native-script source. Source provenance,
  // not its implementation language, determines CallSite.isNative().
  record->initReservedSlot(SourceObject, NullValue());
  record->initReservedSlot(Flags, Int32Value(flags));
  record->initReservedSlot(ScriptName, NullValue());
  record->initReservedSlot(SourceURL, NullValue());
  CaptureGeneratorName(record, receiver);
  result.set(record);
  return true;
}

bool js::RecordNativePromiseGeneratorInvocation(JSContext* cx, HandleObject object) {
  if (!cx->realm()->creationOptions().v8ErrorStackLimits()) return true;
  Rooted<AbstractGeneratorObject*> generator(cx, &object->as<AbstractGeneratorObject>());
  generator->setReceiver(MagicValue(JS_GENERIC_MAGIC));
  // Synchronous generators never participate in the Promise continuation
  // graph. Their live frames still use ordinary capture when requested.
  RootedFunction expectedFunction(cx, &generator->callee());
  if (!expectedFunction->isAsync()) return true;
  FrameIter iter(cx);
  if (iter.done() || !iter.isFunctionFrame() || !iter.matchCallee(cx, expectedFunction)) return true;
  // The actual receiver of the invocation, including an initialized boxed this.
  // It isn't inferred from names or globals after suspension.
  RootedValue receiver(cx, UndefinedValue());
  if (!CaptureNativeFrameReceiver(cx, iter, &receiver) ||
      (!receiver.isMagic() && !cx->compartment()->wrap(cx, &receiver))) return false;
  generator->setReceiver(receiver);
  return true;
}

bool NativeStackFrameData::capturePromise(JSContext* cx,
    const NativePromiseStackSnapshot& snapshot, MutableHandleObject result) {
  SavedStacks::AutoReentrancyGuard guard(cx->realm()->savedStacks());
  RootedObject function(cx, snapshot.combinator), source(cx);
  RootedValue receiver(cx, snapshot.constructor ? ObjectValue(*snapshot.constructor) : UndefinedValue());
  RootedValue scriptName(cx, NullValue()), sourceURL(cx, NullValue());
  uint32_t flags = HasFunction | Async;
  if (snapshot.generator) {
    Rooted<AbstractGeneratorObject*> generator(cx, &snapshot.generator->as<AbstractGeneratorObject>());
    RootedScript script(cx);
    {
      AutoRealm ar(cx, generator);
      MOZ_ASSERT(generator->isSuspended());
      function = &generator->callee();
      script = generator->callee().nonLazyScript();
      source = script->sourceObject();
      if (script->strict()) flags |= Strict;
      if (script->isStackTransparent()) flags |= StackTransparent;
      ScriptSource* scriptSource = script->scriptSource();
      if (script->isForEval() || isEvalSource(scriptSource)) flags |= Eval;
      if (script->isModule()) flags |= Module;
      if (!(flags & Eval) && scriptSource->filename()) {
        const char* name = scriptSource->filename();
        RootedString value(cx, JS_NewStringCopyUTF8Z(cx, JS::ConstUTF8CharsZ(name, std::strlen(name))));
        if (!value) return false;
        scriptName.setString(value);
      }
      if (scriptSource->hasDisplayURL()) {
        RootedString value(cx, JS_NewUCStringCopyZ(cx, scriptSource->displayURL()));
        if (!value) return false;
        sourceURL.setString(value);
      }
      if (!generator->receiver().isMagic() ||
          generator->receiver().whyMagic() != JS_GENERIC_MAGIC) {
        receiver = generator->receiver();
      } else if (!GetThisValueForDebuggerSuspendedGeneratorMaybeOptimizedOut(cx, *generator, script, &receiver)) {
        return false;
      }
    }
  } else {
    MOZ_ASSERT(snapshot.kind != NativePromiseCombinatorKind::None);
    flags |= PromiseCombinator | PublicBuiltin;
  }
  if (receiver.isMagic()) flags |= ReceiverUnavailable;
  if (!cx->compartment()->wrap(cx, &function) || !cx->compartment()->wrap(cx, &source) ||
      (!receiver.isMagic() && !cx->compartment()->wrap(cx, &receiver)) ||
      !cx->compartment()->wrap(cx, &scriptName) || !cx->compartment()->wrap(cx, &sourceURL)) return false;
  Rooted<NativeStackFrameData*> record(cx, NewObjectWithGivenProto<NativeStackFrameData>(cx, nullptr));
  if (!record) return false;
  record->initReservedSlot(Function, ObjectOrNullValue(function));
  record->initReservedSlot(Receiver, receiver);
  record->initReservedSlot(SourceObject, ObjectOrNullValue(source));
  record->initReservedSlot(Flags, Int32Value(flags));
  record->initReservedSlot(ScriptName, scriptName);
  record->initReservedSlot(SourceURL, sourceURL);
  record->initReservedSlot(BuiltinMetadata, Int32Value(uint32_t(snapshot.kind)));
  record->initReservedSlot(PromiseIndex, snapshot.generator ? NullValue() : NumberValue(snapshot.index));
  result.set(record);
  return true;
}

namespace {

class AutoNativeErrorFormatting {
  JSContext* context_;
  bool prior_;
 public:
  explicit AutoNativeErrorFormatting(JSContext* cx)
      : context_(cx), prior_(cx->nativeErrorStackFormatting) {
    cx->nativeErrorStackFormatting = true;
  }
  ~AutoNativeErrorFormatting() {
    context_->nativeErrorStackFormatting = prior_;
  }
};

class ErrorStackData : public NativeObject {
 public:
  static const JSClass class_;
  enum {
    Frames,
    CachedValue,
    Cached,
    OriginalMessage,
    PreferOriginalMessage,
    // The place in a text that the error is about, for SetNativeErrorLocation.
    OwnName,
    OwnLine,
    OwnColumn,
    SlotCount
  };
};

const JSClass ErrorStackData::class_ = {
    "NativeErrorStackData", JSCLASS_HAS_RESERVED_SLOTS(ErrorStackData::SlotCount)};

ErrorStackData* LookupStackData(JSObject* obj) {
  JSObject* data = ObjectRealm::get(obj).getErrorStackData(obj);
  return data ? &data->as<ErrorStackData>() : nullptr;
}

// Use real property reads/conversions, retaining the captured original message
// for built-in errors. captureStackTrace targets instead read their message at
// formatting time. This must not invoke an overridden Error.prototype.toString.
bool ErrorHeader(JSContext* cx, HandleObject receiver,
                 Handle<ErrorStackData*> data, MutableHandleString result) {
  RootedValue value(cx);
  if (!GetProperty(cx, receiver, receiver, cx->names().name, &value)) {
    return false;
  }
  RootedString name(cx, value.isUndefined() ? cx->names().Error
                                           : ToString<CanGC>(cx, value));
  if (!name) {
    return false;
  }
  if (data && data->getReservedSlot(ErrorStackData::PreferOriginalMessage)
                  .toBoolean()) {
    value = data->getReservedSlot(ErrorStackData::OriginalMessage);
  } else if (!GetProperty(cx, receiver, receiver, cx->names().message, &value)) {
    return false;
  }
  RootedString message(cx, value.isUndefined() ? cx->runtime()->emptyString
                                              : ToString<CanGC>(cx, value));
  if (!message) {
    return false;
  }
  if (name->empty()) {
    result.set(message);
    return true;
  }
  if (message->empty()) {
    result.set(name);
    return true;
  }
  JSStringBuilder builder(cx);
  if (!builder.append(name) || !builder.append(": ") ||
      !builder.append(message)) {
    return false;
  }
  result.set(builder.finishString());
  return bool(result);
}

bool ErrorHeaderWithFallback(JSContext* cx, HandleObject receiver,
                             Handle<ErrorStackData*> data,
                             MutableHandleString result) {
  if (ErrorHeader(cx, receiver, data, result)) {
    return true;
  }
  // Termination/OOM must propagate. Only an authored header-conversion failure
  // follows the native default formatter's exception-string fallback.
  if (!cx->isExceptionPending() || cx->isThrowingOutOfMemory() ||
      cx->isThrowingOverRecursed()) {
    return false;
  }
  RootedValue exception(cx);
  if (!cx->getPendingException(&exception)) {
    return false;
  }
  cx->clearPendingException();
  RootedString exceptionString(cx);
  if (exception.isObject()) {
    RootedObject thrown(cx, &exception.toObject());
    Rooted<ErrorStackData*> thrownData(cx, LookupStackData(thrown));
    if (!ErrorHeader(cx, thrown, thrownData, &exceptionString)) {
      if (!cx->isExceptionPending() || cx->isThrowingOutOfMemory() ||
          cx->isThrowingOverRecursed()) {
        return false;
      }
      cx->clearPendingException();
    }
  }
  JSStringBuilder builder(cx);
  const bool started = exceptionString ? builder.append("<error: ")
                                        : builder.append("<error>");
  if (!started ||
      (exceptionString && (!builder.append(exceptionString) ||
                           !builder.append('>')))) {
    return false;
  }
  result.set(builder.finishString());
  return bool(result);
}

bool StackGetterImpl(JSContext* cx, unsigned argc, Value* vp) {
  CallArgs args = CallArgsFromVp(argc, vp);
  args.rval().setUndefined();
  if (!args.thisv().isObject()) {
    return true;
  }
  RootedObject receiver(cx, CheckedUnwrapStatic(&args.thisv().toObject()));
  if (!receiver) {
    ReportAccessDenied(cx);
    return false;
  }
  RootedValue value(cx);
  {
    JSAutoRealm ar(cx, receiver);
    Rooted<ErrorStackData*> data(cx, LookupStackData(receiver));
    if (!data) {
      return true;
    }
    if (!data->getReservedSlot(ErrorStackData::Cached).toBoolean()) {
      const bool useFormatter = !cx->nativeErrorStackFormatting;
      AutoNativeErrorFormatting restore(cx);
      RootedObject stack(
          cx, data->getReservedSlot(ErrorStackData::Frames).toObjectOrNull());
      RootedObject constructor(cx, cx->global()->maybeGetConstructor(JSProto_Error));
      RootedValue formatter(cx);
      if (useFormatter && constructor &&
          !GetProperty(cx, constructor, constructor, cx->names().prepareStackTrace,
                       &formatter)) return false;
      // The V8 formatter hook dispatches an actual function, not an arbitrary
      // callable proxy. Inspect the real callable kind without page traps.
      RootedObject formatterKind(cx, formatter.isObject()
          ? CheckedUnwrapStatic(&formatter.toObject()) : nullptr);
      if (useFormatter && formatter.isObject() &&
          formatterKind && formatterKind->is<JSFunction>()) {
        RootedObject sites(cx);
        if (!BuildNativeCallSites(cx, stack, &sites)) return false;
        RootedValue thisValue(cx, ObjectValue(*constructor));
        JS::RootedValueArray<2> arguments(cx);
        arguments[0].setObject(*receiver);
        arguments[1].setObject(*sites);
        if (!JS::Call(cx, thisValue, formatter, arguments, &value)) {
          TraceNativeStackOutcome(18, false, UndefinedValue());
          return false;
        }
        TraceNativeStackOutcome(18, true, value);
      } else {
        RootedString header(cx), formatted(cx);
        if (!ErrorHeaderWithFallback(cx, receiver, data, &header) ||
            !FormatNativeErrorStack(cx, stack, header, &formatted)) {
          return false;
        }
        // A header getter can assign .stack or recapture the frames.
        // Finish the in-flight read and update the current record below.
        value.setString(formatted);
        TraceNativeStackOutcome(19, true, value);
      }
      Rooted<ErrorStackData*> current(cx, LookupStackData(receiver));
      if (current) {
        current->setReservedSlot(ErrorStackData::CachedValue, value);
        current->setReservedSlot(ErrorStackData::Cached, BooleanValue(true));
      }
    } else {
      value = data->getReservedSlot(ErrorStackData::CachedValue);
    }
  }
  if (!cx->compartment()->wrap(cx, &value)) {
    return false;
  }
  args.rval().set(value);
  return true;
}

bool StackGetter(JSContext* cx, unsigned argc, Value* vp) {
  bool success = StackGetterImpl(cx, argc, vp);
  CallArgs args = CallArgsFromVp(argc, vp);
  TraceNativeStackOutcome(17, success,
      success ? args.rval().get() : UndefinedValue());
  return success;
}

bool StackSetter(JSContext* cx, unsigned argc, Value* vp) {
  CallArgs args = CallArgsFromVp(argc, vp);
  args.rval().setUndefined();
  if (!args.thisv().isObject()) {
    return true;
  }
  RootedObject receiver(cx, CheckedUnwrapStatic(&args.thisv().toObject()));
  if (!receiver) {
    ReportAccessDenied(cx);
    return false;
  }
  RootedValue value(cx, args.get(0));
  JSAutoRealm ar(cx, receiver);
  if (!cx->compartment()->wrap(cx, &value)) {
    return false;
  }
  if (auto* data = LookupStackData(receiver)) {
    data->setReservedSlot(ErrorStackData::CachedValue, value);
    data->setReservedSlot(ErrorStackData::Cached, BooleanValue(true));
  }
  return true;
}

}  // namespace

bool js::ReadNativeErrorStackFrameValue(JSContext* cx, HandleObject receiver,
                                        uint32_t index, uint32_t field,
                                        MutableHandleValue result) {
  if (JS::GetObjectRealmOrNull(receiver) != cx->realm() ||
      field >= NativeStackFrameData::SlotCount) {
    return false;
  }
  Rooted<ErrorStackData*> data(cx, LookupStackData(receiver));
  if (!data) {
    return false;
  }
  RootedObject saved(cx, data->getReservedSlot(ErrorStackData::Frames)
                             .toObjectOrNull());
  if (!saved) {
    return false;
  }
  saved = CheckedUnwrapStatic(saved);
  if (!saved || !saved->is<SavedFrame>()) {
    return false;
  }
  Rooted<SavedFrame*> top(cx, &saved->as<SavedFrame>());
  for (Handle<SavedFrame*> frame : SavedFrame::RootedRange(cx, top)) {
    if (frame->getPrincipals() != cx->realm()->principals() ||
        frame->isSelfHosted(cx)) {
      continue;
    }
    if (index-- != 0) {
      continue;
    }
    RootedObject record(cx, frame->getNativeStackFrameData());
    if (!record || !(record = CheckedUnwrapStatic(record))) {
      return false;
    }
    {
      JSAutoRealm ar(cx, record);
      result.set(record->as<NativeStackFrameData>().getReservedSlot(field));
    }
    return !result.isMagic() && cx->compartment()->wrap(cx, result);
  }
  return false;
}

JSObject* js::NativeErrorFrames(JSObject* object) {
  ErrorStackData* data = LookupStackData(object);
  JSObject* frames =
      data ? data->getReservedSlot(ErrorStackData::Frames).toObjectOrNull()
           : nullptr;
  return frames ? CheckedUnwrapStatic(frames) : nullptr;
}

void js::SetNativeErrorLocation(JSObject* error, JSString* name, uint32_t line,
                                uint32_t column) {
  if (ErrorStackData* data = LookupStackData(error)) {
    data->setReservedSlot(ErrorStackData::OwnName,
                          name ? StringValue(name) : NullValue());
    data->setReservedSlot(ErrorStackData::OwnLine, NumberValue(line));
    data->setReservedSlot(ErrorStackData::OwnColumn, NumberValue(column));
  }
}

bool js::GetNativeErrorLocation(JSObject* error, MutableHandleString name,
                                uint32_t* line, uint32_t* column) {
  ErrorStackData* data = LookupStackData(error);
  if (!data || !data->getReservedSlot(ErrorStackData::OwnLine).isNumber()) {
    return false;
  }
  const Value& text = data->getReservedSlot(ErrorStackData::OwnName);
  name.set(text.isString() ? text.toString() : nullptr);
  *line = data->getReservedSlot(ErrorStackData::OwnLine).toNumber();
  *column = data->getReservedSlot(ErrorStackData::OwnColumn).toNumber();
  return true;
}

bool js::InstallNativeErrorStack(JSContext* cx, HandleObject receiver,
                                 HandleObject stack, bool enabled,
                                 HandleString originalMessage,
                                 bool preferOriginalMessage,
                                 bool initializingError) {
  // A same-origin cross-compartment wrapper is not the private-record key.
  // Enter the checked actual target's realm; its own shared accessors must
  // likewise belong to that realm. Ordinary JS proxies are not unwrapped.
  RootedObject target(cx, CheckedUnwrapStatic(receiver));
  if (!target) {
    ReportAccessDenied(cx);
    return false;
  }
  JSAutoRealm ar(cx, target);
  RootedObject savedFrames(cx, stack);
  RootedString message(cx, originalMessage);
  if (!cx->compartment()->wrap(cx, &savedFrames) ||
      (message && !cx->compartment()->wrap(cx, &message))) {
    return false;
  }
  // Recapturing frames must not overwrite the original built-in message.
  // Keep this lifetime independent of the current frame/cache generation.
  Rooted<ErrorStackData*> prior(cx, LookupStackData(target));
  if (!preferOriginalMessage && prior &&
      prior->getReservedSlot(ErrorStackData::PreferOriginalMessage).toBoolean()) {
    Value original = prior->getReservedSlot(ErrorStackData::OriginalMessage);
    message = original.isString() ? original.toString() : nullptr;
    preferOriginalMessage = true;
  }
  auto& globalData = cx->global()->data();
  if (!globalData.nativeErrorStackGetter) {
    RootedFunction getter(cx, NewNativeFunction(cx, StackGetter, 0, nullptr));
    RootedFunction setter(cx, NewNativeFunction(cx, StackSetter, 1, nullptr));
    if (!getter || !setter) {
      return false;
    }
    globalData.nativeErrorStackGetter = getter;
    globalData.nativeErrorStackSetter = setter;
  }
  Rooted<ErrorStackData*> data(
      cx, NewObjectWithGivenProto<ErrorStackData>(cx, nullptr));
  if (!data) {
    return false;
  }
  data->initReservedSlot(ErrorStackData::Frames, ObjectOrNullValue(savedFrames));
  data->initReservedSlot(ErrorStackData::CachedValue, UndefinedValue());
  data->initReservedSlot(ErrorStackData::Cached, BooleanValue(!enabled));
  data->initReservedSlot(ErrorStackData::OriginalMessage,
                          message ? StringValue(message) : UndefinedValue());
  data->initReservedSlot(ErrorStackData::PreferOriginalMessage,
                          BooleanValue(preferOriginalMessage));
  RootedObject getter(cx, globalData.nativeErrorStackGetter);
  RootedObject setter(cx, globalData.nativeErrorStackSetter);
  RootedId id(cx, NameToId(cx->names().stack));
  if (initializingError) {
    MOZ_ASSERT(target->is<ErrorObject>());
    Rooted<ErrorObject*> error(cx, &target->as<ErrorObject>());
    if (!ErrorObject::initStackAccessor(cx, error, getter, setter)) {
      return false;
    }
  } else {
    if (!DefineAccessorProperty(cx, target, id, getter, setter, 0)) {
      return false;
    }
  }
  return ObjectRealm::get(target).putErrorStackData(cx, target, data);
}
