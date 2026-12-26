/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this file,
 * You can obtain one at http://mozilla.org/MPL/2.0/. */

#define __STDC_LIMIT_MACROS
#include <stdint.h>

#include <type_traits>
#include <utility>

#include "js-config.h"

#ifdef JS_DEBUG
// A hack for MFBT. Guard objects need this to work.
#  define DEBUG 1
#endif

#include "assert.h"
#include "js/friend/StackLimits.h"
#include "js/BigInt.h"
#include "js/BuildId.h"
#include "js/Class.h"
#include "js/ColumnNumber.h"
#include "js/ErrorReport.h"
#include "js/HeapAPI.h"
#include "js/Id.h"
#include "js/MemoryMetrics.h"
#include "js/Modules.h"  // include for JS::GetModulePrivate
#include <chrono>
#include <thread>

#include "js/Prefs.h"
#include "js/Principals.h"
#include "js/Promise.h"
#include "js/Proxy.h"
#include "js/Realm.h"
#include "js/RealmOptions.h"
#include "js/RegExp.h"
#include "js/ScalarType.h"
#include "js/String.h"
#include "js/StructuredClone.h"
#include "js/Wrapper.h"
#include "js/experimental/CompileScript.h"
#include "js/experimental/JSStencil.h"
#include "js/experimental/JitInfo.h"
#include "js/experimental/TypedData.h"
#include "js/friend/DumpFunctions.h"
#include "js/friend/ErrorMessages.h"
#include "js/friend/MicroTask.h"
#include "js/friend/Wrapper.h"
#include "jsapi.h"
#include "jsfriendapi.h"
#include "mozilla/PodOperations.h"

#ifndef RUST_BINDGEN
#  include "js/AllocPolicy.h"
#  include "js/Array.h"
#  include "js/PropertyAndElement.h"
#  include "js/Vector.h"
#  include "util/Text.h"
#  include "vm/BigIntType.h"
#  include "vm/ConversionFailure.h"
#  include "vm/FrameIter.h"
#  include "vm/HelperThreads.h"
#  include "vm/JSFunction.h"
#  include "vm/JSScript.h"
#  include "vm/ChromiumReport.h"
#  include "vm/NativeErrorStack.h"
#  include "vm/NativeInvocation.h"
#  include "js/CallAndConstruct.h"
#  include "js/GCAPI.h"
#endif

typedef bool (*WantToMeasure)(JSObject* obj);
typedef size_t (*GetSize)(JSObject* obj);
typedef void (*StringCallback)(const char* ptr, size_t len, void* target);

WantToMeasure gWantToMeasure = nullptr;

class RustJobQueue;

struct JobQueueTraps {
  bool (*getHostDefinedData)(
      JSContext* cx, JS::MutableHandle<JSObject*> incumbentGlobal,
      JS::MutableHandle<JSObject*> optionalHostDefinedData);
  bool (*getHostDefinedGlobal)(JSContext* cx,
                               JS::MutableHandle<JSObject*> data);
  void (*runJobs)(JSContext* cx);
  void (*traceNonGCThingMicroTask)(JSTracer* trc, JS::Value* valuePtr);
};

class RustJobQueue : public JS::JobQueue {
  JobQueueTraps mTraps;
  bool draining;

 public:
  RustJobQueue(const JobQueueTraps& aTraps) : mTraps(aTraps), draining(false) {}

  virtual bool getHostDefinedData(
      JSContext* cx, JS::MutableHandle<JSObject*> incumbentGlobal,
      JS::MutableHandle<JSObject*> optionalHostDefinedData) const override {
    return mTraps.getHostDefinedData(cx, incumbentGlobal,
                                     optionalHostDefinedData);
  }
  virtual bool getHostDefinedGlobal(
      JSContext* cx, JS::MutableHandle<JSObject*> data) const override {
    return mTraps.getHostDefinedGlobal(cx, data);
  }
  virtual void runJobs(JSContext* cx) override { mTraps.runJobs(cx); }

  bool isDrainingStopped() const override { return false; }

  virtual void traceNonGCThingMicroTask(JSTracer* trc,
                                        JS::Value* valuePtr) override {
    mTraps.traceNonGCThingMicroTask(trc, valuePtr);
  }

 private:
  class SavedQueue : public JS::JobQueue::SavedJobQueue {
   public:
    explicit SavedQueue(JSContext* cx, RustJobQueue* queue)
        : cx(cx), mQueue(queue) {
      // assert that the context’s jobQueue hasn’t been changed or cleared with
      // SetJobQueue(nullptr) or DestroyContext().
      MOZ_ASSERT(JS::GetJobQueue(cx) == mQueue);

      mSavedMicroTaskQueue = JS::SaveMicroTaskQueue(cx);
      draining = mQueue->draining;
      mQueue->draining = false;
    }

    ~SavedQueue() {
      // assert that the context’s jobQueue hasn’t been changed or cleared with
      // SetJobQueue(nullptr) or DestroyContext().
      MOZ_ASSERT(JS::GetJobQueue(cx) == mQueue);

      // Check that the current queue is empty, as required by the SavedJobQueue
      // contract.
      MOZ_ASSERT(JS::GetRegularMicroTaskCount(cx) == 0);

      JS::RestoreMicroTaskQueue(cx, std::move(mSavedMicroTaskQueue));

      mQueue->draining = draining;
    }

   private:
    JSContext* cx;
    js::UniquePtr<JS::SavedMicroTaskQueue> mSavedMicroTaskQueue;
    RustJobQueue* mQueue;
    bool draining;
  };

  virtual js::UniquePtr<SavedJobQueue> saveJobQueue(JSContext* cx) override {
    auto result = js::MakeUnique<SavedQueue>(cx, this);
    if (!result) {
      // “On OOM, this should call JS_ReportOutOfMemory on the given JSContext,
      // and return a null UniquePtr.”
      //
      // When the allocation in MakeUnique() fails, the SavedQueue constructor
      // is never called, so this->mQueue is still set to the old queue.
      js::ReportOutOfMemory(cx);
      return nullptr;
    }
    return result;
  }
};

struct JSExternalStringCallbacksTraps {
  void (*latin1Finalize)(const void* privateData, JS::Latin1Char* chars);
  void (*utf16Finalize)(const void* privateData, char16_t* chars);
  size_t (*latin1SizeOfBuffer)(const void* privateData,
                               const JS::Latin1Char* chars,
                               mozilla::MallocSizeOf mallocSizeOf);
  size_t (*utf16SizeOfBuffer)(const void* privateData, const char16_t* chars,
                              mozilla::MallocSizeOf mallocSizeOf);
};

class RustJSExternalStringCallbacks final : public JSExternalStringCallbacks {
  JSExternalStringCallbacksTraps mTraps;
  void* privateData;

 public:
  RustJSExternalStringCallbacks(const JSExternalStringCallbacksTraps& aTraps,
                                void* privateData)
      : mTraps(aTraps), privateData(privateData) {}

  void finalize(JS::Latin1Char* chars) const override {
    return mTraps.latin1Finalize(privateData, chars);
  }

  void finalize(char16_t* chars) const override {
    return mTraps.utf16Finalize(privateData, chars);
  }

  size_t sizeOfBuffer(const JS::Latin1Char* chars,
                      mozilla::MallocSizeOf mallocSizeOf) const override {
    return mTraps.latin1SizeOfBuffer(privateData, chars, mallocSizeOf);
  }

  size_t sizeOfBuffer(const char16_t* chars,
                      mozilla::MallocSizeOf mallocSizeOf) const override {
    return mTraps.utf16SizeOfBuffer(privateData, chars, mallocSizeOf);
  }
};

struct ProxyTraps {
  bool (*enter)(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
                js::BaseProxyHandler::Action action, bool* bp);

  bool (*getOwnPropertyDescriptor)(
      JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
      JS::MutableHandle<JS::PropertyDescriptor> desc, bool* isNone);
  bool (*defineProperty)(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
                         JS::Handle<JS::PropertyDescriptor> desc,
                         JS::ObjectOpResult& result);
  bool (*ownPropertyKeys)(JSContext* cx, JS::HandleObject proxy,
                          JS::MutableHandleIdVector props);
  bool (*delete_)(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
                  JS::ObjectOpResult& result);

  bool (*enumerate)(JSContext* cx, JS::HandleObject proxy,
                    JS::MutableHandleIdVector props);

  bool (*getPrototypeIfOrdinary)(JSContext* cx, JS::HandleObject proxy,
                                 bool* isOrdinary,
                                 JS::MutableHandleObject protop);
  bool (*getPrototype)(JSContext* cx, JS::HandleObject proxy,
                       JS::MutableHandleObject protop);
  bool (*setPrototype)(JSContext* cx, JS::HandleObject proxy,
                       JS::HandleObject proto, JS::ObjectOpResult& result);
  bool (*setImmutablePrototype)(JSContext* cx, JS::HandleObject proxy,
                                bool* succeeded);

  bool (*preventExtensions)(JSContext* cx, JS::HandleObject proxy,
                            JS::ObjectOpResult& result);

  bool (*isExtensible)(JSContext* cx, JS::HandleObject proxy, bool* succeeded);

  bool (*has)(JSContext* cx, JS::HandleObject proxy, JS::HandleId id, bool* bp);
  bool (*get)(JSContext* cx, JS::HandleObject proxy, JS::HandleValue receiver,
              JS::HandleId id, JS::MutableHandleValue vp);
  bool (*set)(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
              JS::HandleValue v, JS::HandleValue receiver,
              JS::ObjectOpResult& result);

  bool (*call)(JSContext* cx, JS::HandleObject proxy, const JS::CallArgs& args);
  bool (*construct)(JSContext* cx, JS::HandleObject proxy,
                    const JS::CallArgs& args);

  bool (*hasOwn)(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
                 bool* bp);
  bool (*getOwnEnumerablePropertyKeys)(JSContext* cx, JS::HandleObject proxy,
                                       JS::MutableHandleIdVector props);
  bool (*nativeCall)(JSContext* cx, JS::IsAcceptableThis test,
                     JS::NativeImpl impl, JS::CallArgs args);
  bool (*objectClassIs)(JS::HandleObject obj, js::ESClass classValue,
                        JSContext* cx);
  const char* (*className)(JSContext* cx, JS::HandleObject proxy);
  JSString* (*fun_toString)(JSContext* cx, JS::HandleObject proxy,
                            bool isToString);
  // bool (*regexp_toShared)(JSContext *cx, JS::HandleObject proxy, RegExpGuard
  // *g);
  bool (*boxedValue_unbox)(JSContext* cx, JS::HandleObject proxy,
                           JS::MutableHandleValue vp);
  bool (*defaultValue)(JSContext* cx, JS::HandleObject obj, JSType hint,
                       JS::MutableHandleValue vp);
  void (*trace)(JSTracer* trc, JSObject* proxy);
  void (*finalize)(JS::GCContext* cx, JSObject* proxy);
  size_t (*objectMoved)(JSObject* proxy, JSObject* old);

  bool (*isCallable)(JSObject* obj);
  bool (*isConstructor)(JSObject* obj);

  // getElements

  // weakmapKeyDelegate
  // isScripted
};

typedef void (*InvokeScriptPreparerHook)(
    JS::HandleObject global, js::ScriptEnvironmentPreparer::Closure& closure);

struct RustEnvironmentPreparer : public js::ScriptEnvironmentPreparer {
  explicit RustEnvironmentPreparer(InvokeScriptPreparerHook hook)
      : invokeScriptPreparerHook(hook) {}
  void invoke(JS::HandleObject global, Closure& closure) override {
    MOZ_ASSERT(JS_IsGlobalObject(global));

    if (invokeScriptPreparerHook) {
      invokeScriptPreparerHook(global, closure);
    }
  }

 private:
  InvokeScriptPreparerHook invokeScriptPreparerHook;
};

void RegisterScriptEnvironmentPreparer(JSContext* cx,
                                       InvokeScriptPreparerHook hook) {
  js::SetScriptEnvironmentPreparer(cx, new RustEnvironmentPreparer(hook));
}

bool RunScriptEnvironmentPreparerClosure(
    JSContext* cx, js::ScriptEnvironmentPreparer::Closure& closure) {
  MOZ_ASSERT(!JS_IsExceptionPending(cx));

  bool result = closure(cx);

  if (result) {
    MOZ_ASSERT(!JS_IsExceptionPending(cx));
  }

  return result;
}

static int BaseHandlerFamily;
static int ForwardingHandlerFamily;

#define DEFER_TO_TRAP_OR_BASE_CLASS(_base)                                    \
                                                                              \
  /* Standard internal methods. */                                            \
  virtual bool enumerate(JSContext* cx, JS::HandleObject proxy,               \
                         JS::MutableHandleIdVector props) const override {    \
    return mTraps.enumerate ? mTraps.enumerate(cx, proxy, props)              \
                            : _base::enumerate(cx, proxy, props);             \
  }                                                                           \
                                                                              \
  virtual bool has(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,    \
                   bool* bp) const override {                                 \
    return mTraps.has ? mTraps.has(cx, proxy, id, bp)                         \
                      : _base::has(cx, proxy, id, bp);                        \
  }                                                                           \
                                                                              \
  virtual bool get(JSContext* cx, JS::HandleObject proxy,                     \
                   JS::HandleValue receiver, JS::HandleId id,                 \
                   JS::MutableHandleValue vp) const override {                \
    return mTraps.get ? mTraps.get(cx, proxy, receiver, id, vp)               \
                      : _base::get(cx, proxy, receiver, id, vp);              \
  }                                                                           \
                                                                              \
  virtual bool set(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,    \
                   JS::HandleValue v, JS::HandleValue receiver,               \
                   JS::ObjectOpResult& result) const override {               \
    return mTraps.set ? mTraps.set(cx, proxy, id, v, receiver, result)        \
                      : _base::set(cx, proxy, id, v, receiver, result);       \
  }                                                                           \
                                                                              \
  virtual bool call(JSContext* cx, JS::HandleObject proxy,                    \
                    const JS::CallArgs& args) const override {                \
    return mTraps.call ? mTraps.call(cx, proxy, args)                         \
                       : _base::call(cx, proxy, args);                        \
  }                                                                           \
                                                                              \
  virtual bool construct(JSContext* cx, JS::HandleObject proxy,               \
                         const JS::CallArgs& args) const override {           \
    return mTraps.construct ? mTraps.construct(cx, proxy, args)               \
                            : _base::construct(cx, proxy, args);              \
  }                                                                           \
                                                                              \
  /* Spidermonkey extensions. */                                              \
  virtual bool hasOwn(JSContext* cx, JS::HandleObject proxy, JS::HandleId id, \
                      bool* bp) const override {                              \
    return mTraps.hasOwn ? mTraps.hasOwn(cx, proxy, id, bp)                   \
                         : _base::hasOwn(cx, proxy, id, bp);                  \
  }                                                                           \
                                                                              \
  virtual bool getOwnEnumerablePropertyKeys(                                  \
      JSContext* cx, JS::HandleObject proxy, JS::MutableHandleIdVector props) \
      const override {                                                        \
    return mTraps.getOwnEnumerablePropertyKeys                                \
               ? mTraps.getOwnEnumerablePropertyKeys(cx, proxy, props)        \
               : _base::getOwnEnumerablePropertyKeys(cx, proxy, props);       \
  }                                                                           \
                                                                              \
  virtual bool nativeCall(JSContext* cx, JS::IsAcceptableThis test,           \
                          JS::NativeImpl impl, const JS::CallArgs& args)      \
      const override {                                                        \
    return mTraps.nativeCall ? mTraps.nativeCall(cx, test, impl, args)        \
                             : _base::nativeCall(cx, test, impl, args);       \
  }                                                                           \
                                                                              \
  virtual const char* className(JSContext* cx, JS::HandleObject proxy)        \
      const override {                                                        \
    return mTraps.className ? mTraps.className(cx, proxy)                     \
                            : _base::className(cx, proxy);                    \
  }                                                                           \
                                                                              \
  virtual JSString* fun_toString(JSContext* cx, JS::HandleObject proxy,       \
                                 bool isToString) const override {            \
    return mTraps.fun_toString ? mTraps.fun_toString(cx, proxy, isToString)   \
                               : _base::fun_toString(cx, proxy, isToString);  \
  }                                                                           \
                                                                              \
  virtual bool boxedValue_unbox(JSContext* cx, JS::HandleObject proxy,        \
                                JS::MutableHandleValue vp) const override {   \
    return mTraps.boxedValue_unbox ? mTraps.boxedValue_unbox(cx, proxy, vp)   \
                                   : _base::boxedValue_unbox(cx, proxy, vp);  \
  }                                                                           \
                                                                              \
  virtual void trace(JSTracer* trc, JSObject* proxy) const override {         \
    mTraps.trace ? mTraps.trace(trc, proxy) : _base::trace(trc, proxy);       \
  }                                                                           \
                                                                              \
  virtual void finalize(JS::GCContext* context, JSObject* proxy)              \
      const override {                                                        \
    mTraps.finalize ? mTraps.finalize(context, proxy)                         \
                    : _base::finalize(context, proxy);                        \
  }                                                                           \
                                                                              \
  virtual size_t objectMoved(JSObject* proxy, JSObject* old) const override { \
    return mTraps.objectMoved ? mTraps.objectMoved(proxy, old)                \
                              : _base::objectMoved(proxy, old);               \
  }                                                                           \
                                                                              \
  virtual bool isCallable(JSObject* obj) const override {                     \
    return mTraps.isCallable ? mTraps.isCallable(obj)                         \
                             : _base::isCallable(obj);                        \
  }                                                                           \
                                                                              \
  virtual bool isConstructor(JSObject* obj) const override {                  \
    return mTraps.isConstructor ? mTraps.isConstructor(obj)                   \
                                : _base::isConstructor(obj);                  \
  }                                                                           \
                                                                              \
  virtual bool getPrototype(JSContext* cx, JS::HandleObject proxy,            \
                            JS::MutableHandleObject protop) const override {  \
    return mTraps.getPrototype ? mTraps.getPrototype(cx, proxy, protop)       \
                               : _base::getPrototype(cx, proxy, protop);      \
  }                                                                           \
                                                                              \
  virtual bool setPrototype(JSContext* cx, JS::HandleObject proxy,            \
                            JS::HandleObject proto,                           \
                            JS::ObjectOpResult& result) const override {      \
    return mTraps.setPrototype                                                \
               ? mTraps.setPrototype(cx, proxy, proto, result)                \
               : _base::setPrototype(cx, proxy, proto, result);               \
  }                                                                           \
                                                                              \
  virtual bool setImmutablePrototype(JSContext* cx, JS::HandleObject proxy,   \
                                     bool* succeeded) const override {        \
    return mTraps.setImmutablePrototype                                       \
               ? mTraps.setImmutablePrototype(cx, proxy, succeeded)           \
               : _base::setImmutablePrototype(cx, proxy, succeeded);          \
  }

class WrapperProxyHandler : public js::Wrapper {
  ProxyTraps mTraps;

 public:
  WrapperProxyHandler(const ProxyTraps& aTraps)
      : js::Wrapper(0), mTraps(aTraps) {}

  virtual bool finalizeInBackground(const JS::Value& priv) const override {
    return false;
  }

  DEFER_TO_TRAP_OR_BASE_CLASS(js::Wrapper)

  virtual bool getOwnPropertyDescriptor(
      JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
      JS::MutableHandle<mozilla::Maybe<JS::PropertyDescriptor>> desc)
      const override {
    if (mTraps.getOwnPropertyDescriptor) {
      JS::Rooted<JS::PropertyDescriptor> pd(cx);
      bool isNone = true;
      bool result =
          mTraps.getOwnPropertyDescriptor(cx, proxy, id, &pd, &isNone);
      if (isNone) {
        desc.set(mozilla::Nothing());
      } else {
        desc.set(mozilla::Some(pd.get()));
      }
      return result;
    }
    return js::Wrapper::getOwnPropertyDescriptor(cx, proxy, id, desc);
  }

  virtual bool defineProperty(JSContext* cx, JS::HandleObject proxy,
                              JS::HandleId id,
                              JS::Handle<JS::PropertyDescriptor> desc,
                              JS::ObjectOpResult& result) const override {
    return mTraps.defineProperty
               ? mTraps.defineProperty(cx, proxy, id, desc, result)
               : js::Wrapper::defineProperty(cx, proxy, id, desc, result);
  }

  virtual bool ownPropertyKeys(JSContext* cx, JS::HandleObject proxy,
                               JS::MutableHandleIdVector props) const override {
    return mTraps.ownPropertyKeys
               ? mTraps.ownPropertyKeys(cx, proxy, props)
               : js::Wrapper::ownPropertyKeys(cx, proxy, props);
  }

  virtual bool delete_(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
                       JS::ObjectOpResult& result) const override {
    return mTraps.delete_ ? mTraps.delete_(cx, proxy, id, result)
                          : js::Wrapper::delete_(cx, proxy, id, result);
  }

  virtual bool preventExtensions(JSContext* cx, JS::HandleObject proxy,
                                 JS::ObjectOpResult& result) const override {
    return mTraps.preventExtensions
               ? mTraps.preventExtensions(cx, proxy, result)
               : js::Wrapper::preventExtensions(cx, proxy, result);
  }

  virtual bool isExtensible(JSContext* cx, JS::HandleObject proxy,
                            bool* succeeded) const override {
    return mTraps.isExtensible
               ? mTraps.isExtensible(cx, proxy, succeeded)
               : js::Wrapper::isExtensible(cx, proxy, succeeded);
  }
};

class BaseProxyHandler : public js::BaseProxyHandler {
  ProxyTraps mTraps;
  const void* mExtra;

 public:
  BaseProxyHandler(const ProxyTraps& aTraps, const void* aExtra)
      : js::BaseProxyHandler(&BaseHandlerFamily),
        mTraps(aTraps),
        mExtra(aExtra) {}

  const void* getExtra() const { return mExtra; }

  virtual bool finalizeInBackground(const JS::Value& priv) const override {
    return false;
  }

  DEFER_TO_TRAP_OR_BASE_CLASS(js::BaseProxyHandler)

  virtual bool getOwnPropertyDescriptor(
      JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
      JS::MutableHandle<mozilla::Maybe<JS::PropertyDescriptor>> desc)
      const override {
    JS::Rooted<JS::PropertyDescriptor> pd(cx);
    bool isNone = true;
    bool result = mTraps.getOwnPropertyDescriptor(cx, proxy, id, &pd, &isNone);
    if (isNone) {
      desc.set(mozilla::Nothing());
    } else {
      desc.set(mozilla::Some(pd.get()));
    }
    return result;
  }

  virtual bool defineProperty(JSContext* cx, JS::HandleObject proxy,
                              JS::HandleId id,
                              JS::Handle<JS::PropertyDescriptor> desc,
                              JS::ObjectOpResult& result) const override {
    return mTraps.defineProperty(cx, proxy, id, desc, result);
  }

  virtual bool ownPropertyKeys(JSContext* cx, JS::HandleObject proxy,
                               JS::MutableHandleIdVector props) const override {
    return mTraps.ownPropertyKeys(cx, proxy, props);
  }

  virtual bool delete_(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
                       JS::ObjectOpResult& result) const override {
    return mTraps.delete_(cx, proxy, id, result);
  }

  virtual bool getPrototypeIfOrdinary(
      JSContext* cx, JS::HandleObject proxy, bool* isOrdinary,
      JS::MutableHandleObject protop) const override {
    return mTraps.getPrototypeIfOrdinary(cx, proxy, isOrdinary, protop);
  }

  virtual bool preventExtensions(JSContext* cx, JS::HandleObject proxy,
                                 JS::ObjectOpResult& result) const override {
    return mTraps.preventExtensions(cx, proxy, result);
  }

  virtual bool isExtensible(JSContext* cx, JS::HandleObject proxy,
                            bool* succeeded) const override {
    return mTraps.isExtensible(cx, proxy, succeeded);
  }
};

class ForwardingProxyHandler : public js::ForwardingProxyHandler {
  ProxyTraps mTraps;
  const void* mExtra;

 public:
  ForwardingProxyHandler(const ProxyTraps& aTraps, const void* aExtra)
      : js::ForwardingProxyHandler(&ForwardingHandlerFamily),
        mTraps(aTraps),
        mExtra(aExtra) {}

  const void* getExtra() const { return mExtra; }

  virtual bool finalizeInBackground(const JS::Value& priv) const override {
    return false;
  }

  DEFER_TO_TRAP_OR_BASE_CLASS(js::ForwardingProxyHandler)

  virtual bool getOwnPropertyDescriptor(
      JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
      JS::MutableHandle<mozilla::Maybe<JS::PropertyDescriptor>> desc)
      const override {
    JS::Rooted<JS::PropertyDescriptor> pd(cx);
    bool isNone = true;
    bool result = mTraps.getOwnPropertyDescriptor(cx, proxy, id, &pd, &isNone);
    if (isNone) {
      desc.set(mozilla::Nothing());
    } else {
      desc.set(mozilla::Some(pd.get()));
    }
    return result;
  }

  virtual bool defineProperty(JSContext* cx, JS::HandleObject proxy,
                              JS::HandleId id,
                              JS::Handle<JS::PropertyDescriptor> desc,
                              JS::ObjectOpResult& result) const override {
    return mTraps.defineProperty(cx, proxy, id, desc, result);
  }

  virtual bool ownPropertyKeys(JSContext* cx, JS::HandleObject proxy,
                               JS::MutableHandleIdVector props) const override {
    return mTraps.ownPropertyKeys(cx, proxy, props);
  }

  virtual bool delete_(JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
                       JS::ObjectOpResult& result) const override {
    return mTraps.delete_(cx, proxy, id, result);
  }

  virtual bool getPrototypeIfOrdinary(
      JSContext* cx, JS::HandleObject proxy, bool* isOrdinary,
      JS::MutableHandleObject protop) const override {
    return mTraps.getPrototypeIfOrdinary(cx, proxy, isOrdinary, protop);
  }

  virtual bool preventExtensions(JSContext* cx, JS::HandleObject proxy,
                                 JS::ObjectOpResult& result) const override {
    return mTraps.preventExtensions(cx, proxy, result);
  }

  virtual bool isExtensible(JSContext* cx, JS::HandleObject proxy,
                            bool* succeeded) const override {
    return mTraps.isExtensible(cx, proxy, succeeded);
  }
};

class ServoDOMVisitor : public JS::ObjectPrivateVisitor {
 public:
  size_t sizeOfIncludingThis(nsISupports* aSupports) {
    JSObject* obj = (JSObject*)aSupports;
    size_t result = 0;

    if (get_size != nullptr && obj != nullptr) {
      result = (*get_size)(obj);
    }

    return result;
  }

  GetSize get_size;

  ServoDOMVisitor(GetSize gs, GetISupportsFun getISupports)
      : ObjectPrivateVisitor(getISupports), get_size(gs) {}
};

struct JSPrincipalsCallbacks {
  bool (*write)(JSPrincipals*, JSContext* cx, JSStructuredCloneWriter* writer);
  bool (*isSystemPrincipal)(JSPrincipals*);
  bool (*isAddonPrincipal)(JSPrincipals*);
};

class RustJSPrincipals final : public JSPrincipals {
  JSPrincipalsCallbacks callbacks;
  void* privateData;

 public:
  RustJSPrincipals(const JSPrincipalsCallbacks& callbacks, void* privateData)
      : JSPrincipals{}, callbacks{callbacks}, privateData{privateData} {}

  void* getPrivateData() const { return this->privateData; }

  bool write(JSContext* cx, JSStructuredCloneWriter* writer) override {
    return this->callbacks.write ? this->callbacks.write(this, cx, writer)
                                 : false;
  }

  bool isSystemPrincipal() override {
    return this->callbacks.isSystemPrincipal(this);
  }

  bool isAddonPrincipal() override {
    return this->callbacks.isAddonPrincipal(this);
  }
};

bool ShouldMeasureObject(JSObject* obj, nsISupports** iface) {
  if (obj == nullptr) {
    return false;
  }

  bool want_to_measure = (*gWantToMeasure)(obj);

  if (want_to_measure) {
    *iface = (nsISupports*)obj;
    return true;
  }
  return false;
}

extern "C" {

// Arbitrary-precision Web IDL values cross the Rust boundary as sign and
// little-endian 64-bit words, independent of SpiderMonkey's native digit size.
// Reading/copying a rooted BigInt cannot allocate or invoke JavaScript.
size_t Servo_BigIntWordLength(const JS::BigInt* value);
bool Servo_CopyBigIntWords(const JS::BigInt* value, uint64_t* words, size_t length);
JS::BigInt* Servo_BigIntFromWords(JSContext* cx, bool negative,
                                 const uint64_t* words, size_t length);

// The caller roots input, output and diagnostic slots. Status 1 preserves an
// already-reported failure. Other nonzero statuses describe the conversion's
// own rejection before formatting an embedding-owned error.
// 0 success; 1 already reported; 2 invalid primitive; 3 invalid string;
// 4 non-callable primitive hook; 5 object hook result; 6 no ordinary primitive.
uint32_t Servo_ToBigIntForWebIDL(JSContext* cx, const JS::Value* input,
                                JS::Value* output, JS::Value* diagnostic);

#ifndef RUST_BINDGEN
uint32_t Servo_ToBigIntForWebIDL(JSContext* cx, const JS::Value* input,
                                JS::Value* output, JS::Value* diagnostic) {
  if (!cx || !input || !output || !diagnostic) {
    if (cx) JS_ReportErrorASCII(cx, "Missing native BigInt conversion storage");
    return 1;
  }
  JS::RootedValue value(cx, *input);
  JS::RootedValue detail(cx);
  js::BigIntConversionFailure failure;
  JS::BigInt* result = js::ToBigIntWithFailure(cx, value, &failure, &detail);
  if (result) {
    output->setBigInt(result);
    diagnostic->setUndefined();
    return 0;
  }
  *diagnostic = detail.get();
  switch (failure) {
    case js::BigIntConversionFailure::None:
      return 1;
    case js::BigIntConversionFailure::InvalidPrimitive:
      return 2;
    case js::BigIntConversionFailure::InvalidString:
      return 3;
    case js::BigIntConversionFailure::MethodNotCallable:
      return 4;
    case js::BigIntConversionFailure::MethodReturnedObject:
      return 5;
    case js::BigIntConversionFailure::OrdinaryConversionFailed:
      return 6;
  }
  MOZ_CRASH("Unknown native BigInt conversion failure");
}

size_t Servo_BigIntWordLength(const JS::BigInt* value) {
  static_assert(sizeof(JS::BigInt::Digit) == sizeof(uint32_t) ||
                sizeof(JS::BigInt::Digit) == sizeof(uint64_t));
  if (!value) return 0;
  if constexpr (sizeof(JS::BigInt::Digit) == sizeof(uint64_t)) {
    return value->digitLength();
  } else {
    return (value->digitLength() + 1) / 2;
  }
}

bool Servo_CopyBigIntWords(const JS::BigInt* value, uint64_t* words, size_t length) {
  if (!value || length != Servo_BigIntWordLength(value) ||
      (length && !words)) {
    return false;
  }
  auto digits = value->digits();
  for (size_t index = 0; index < length; ++index) {
    if constexpr (sizeof(JS::BigInt::Digit) == sizeof(uint64_t)) {
      words[index] = digits[index];
    } else {
      const size_t low = index * 2;
      words[index] = uint64_t(digits[low]);
      if (low + 1 < value->digitLength()) {
        words[index] |= uint64_t(digits[low + 1]) << 32;
      }
    }
  }
  return true;
}

JS::BigInt* Servo_BigIntFromWords(JSContext* cx, bool negative,
                                 const uint64_t* words, size_t length) {
  if (length && !words) {
    JS_ReportErrorASCII(cx, "Missing native BigInt word storage");
    return nullptr;
  }
  while (length && words[length - 1] == 0) --length;
  size_t digits = length;
  if constexpr (sizeof(JS::BigInt::Digit) == sizeof(uint32_t)) {
    if (length > SIZE_MAX / 2) {
      JS_ReportAllocationOverflow(cx);
      return nullptr;
    }
    digits = length * 2;
    if (length && !(words[length - 1] >> 32)) --digits;
  }
  // The VM applies its real allocation/size limits and reports failures;
  // no modulo-64 conversion or precision-losing Number is involved.
  JS::BigInt* result = JS::BigInt::createUninitialized(cx, digits, negative && digits);
  if (!result) return nullptr;
  auto storage = result->digits();
  for (size_t index = 0; index < digits; ++index) {
    if constexpr (sizeof(JS::BigInt::Digit) == sizeof(uint64_t)) {
      storage[index] = JS::BigInt::Digit(words[index]);
    } else {
      storage[index] =
          JS::BigInt::Digit(words[index / 2] >> ((index % 2) * 32));
    }
  }
  return result;
}
#endif

// Standalone native BigInt regression access. Only its explicit unit-test
// installer adds these functions to a global; production startup never calls it.
bool InstallNativeBigIntTestFunctions(JSContext* cx, JSObject* global);

#ifndef RUST_BINDGEN
static bool NativeBigIntConversionForTest(JSContext* cx, unsigned argc,
                                          JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  JS::RootedValue input(cx, args.get(0));
  JS::RootedValue output(cx);
  JS::RootedValue diagnostic(cx);
  uint32_t status = Servo_ToBigIntForWebIDL(cx, input.address(),
                                           output.address(), diagnostic.address());
  if (status == 1) return false;
  MOZ_ASSERT(!JS_IsExceptionPending(cx));
  if (args.get(1).isBoolean() && args[1].toBoolean()) {
    JS_GC(cx, JS::GCReason::API);
  }
  JS::RootedObject result(cx, JS::NewArrayObject(cx, 3));
  JS::RootedValue statusValue(cx, JS::Int32Value(status));
  if (!result ||
      !JS_DefineElement(cx, result, 0, statusValue, JSPROP_ENUMERATE) ||
      !JS_DefineElement(cx, result, 1, output, JSPROP_ENUMERATE) ||
      !JS_DefineElement(cx, result, 2, diagnostic, JSPROP_ENUMERATE)) {
    return false;
  }
  args.rval().setObject(*result);
  return true;
}

static bool NativeBigIntWordsForTest(JSContext* cx, unsigned argc,
                                     JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  if (!args.get(0).isBigInt()) {
    JS_ReportErrorASCII(cx, "Native word test requires an actual BigInt");
    return false;
  }
  JS::RootedBigInt value(cx, args[0].toBigInt());
  if (args.get(1).isBoolean() && args[1].toBoolean()) {
    JS_GC(cx, JS::GCReason::API);
  }
  size_t length = Servo_BigIntWordLength(value);
  js::Vector<uint64_t, 0, js::SystemAllocPolicy> words;
  if (!words.resize(length)) {
    JS_ReportOutOfMemory(cx);
    return false;
  }
  if (!Servo_CopyBigIntWords(value, words.begin(), words.length())) {
    JS_ReportErrorASCII(cx, "Native word test copy failed");
    return false;
  }
  JS::RootedObject result(cx, JS::NewArrayObject(cx, 2));
  if (!result) return false;
  JS::RootedObject array(cx, JS::NewArrayObject(cx, length));
  if (!array) return false;
  JS::RootedValue sign(cx, JS::BooleanValue(value->isNegative()));
  JS::RootedValue item(cx);
  if (!JS_DefineElement(cx, result, 0, sign, JSPROP_ENUMERATE)) return false;
  for (size_t index = 0; index < length; ++index) {
    JS::RootedBigInt word(cx, JS::NumberToBigInt(cx, words[index]));
    if (!word) return false;
    item.setBigInt(word);
    if (!JS_DefineElement(cx, array, index, item, JSPROP_ENUMERATE)) return false;
  }
  item.setObject(*array);
  if (!JS_DefineElement(cx, result, 1, item, JSPROP_ENUMERATE)) return false;
  args.rval().setObject(*result);
  return true;
}

static bool NativeBigIntFromWordsForTest(JSContext* cx, unsigned argc,
                                         JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  if (!args.get(0).isBoolean() || !args.get(1).isObject()) {
    JS_ReportErrorASCII(cx, "Native word reconstruction requires sign and array");
    return false;
  }
  JS::RootedObject array(cx, &args[1].toObject());
  uint32_t length;
  if (!JS::GetArrayLength(cx, array, &length)) return false;
  js::Vector<uint64_t, 0, js::SystemAllocPolicy> words;
  if (!words.resize(length)) {
    JS_ReportOutOfMemory(cx);
    return false;
  }
  JS::RootedValue item(cx);
  for (uint32_t index = 0; index < length; ++index) {
    if (!JS_GetElement(cx, array, index, &item)) return false;
    if (!item.isBigInt() || item.toBigInt()->isNegative() ||
        Servo_BigIntWordLength(item.toBigInt()) > 1) {
      JS_ReportErrorASCII(cx, "Native test words must be unsigned 64-bit BigInts");
      return false;
    }
    words[index] = JS::ToBigUint64(item.toBigInt());
  }
  JS::RootedBigInt result(cx, Servo_BigIntFromWords(
      cx, args[0].toBoolean(), words.begin(), words.length()));
  if (!result) return false;
  if (args.get(2).isBoolean() && args[2].toBoolean()) {
    JS_GC(cx, JS::GCReason::API);
  }
  args.rval().setBigInt(result);
  return true;
}

static bool NativeBigIntGCForTest(JSContext* cx, unsigned argc, JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  JS_GC(cx, JS::GCReason::API);
  args.rval().setUndefined();
  return true;
}

bool InstallNativeBigIntTestFunctions(JSContext* cx, JSObject* global) {
  if (!cx || !global) return false;
  JS::RootedObject object(cx, global);
  return JS_DefineFunction(cx, object, "nativeBigIntConversionForTest",
                          NativeBigIntConversionForTest, 2, 0) &&
         JS_DefineFunction(cx, object, "nativeBigIntWordsForTest",
                          NativeBigIntWordsForTest, 2, 0) &&
         JS_DefineFunction(cx, object, "nativeBigIntFromWordsForTest",
                          NativeBigIntFromWordsForTest, 3, 0) &&
         JS_DefineFunction(cx, object, "nativeBigIntGCForTest",
                          NativeBigIntGCForTest, 0, 0);
}
#endif

// Explicitly installed by a native unit test only, never browser startup.
bool InstallNativeInvocationTestFunctions(JSContext* cx, JSObject* global);
void ConfigureNativeInvocationTestTier(JSContext* cx, uint32_t tier);

#ifndef RUST_BINDGEN
static bool ReadNativeInvocationForTest(JSContext* cx, unsigned argc, JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  if (argc < 2 || !args[0].isObject()) return false;
  JS::RootedObject expected(cx, &args[0].toObject());
  JS::RootedValue receiver(cx, args[1]);
  if (argc > 2 && args[2].isBoolean() && args[2].toBoolean()) {
    JS_GC(cx, JS::GCReason::API);
  }
  args.rval().setInt32(js::ProbeNativeInvocationState(cx, expected, receiver));
  return true;
}

static bool NativeResultBeforeCallbackForTest(JSContext* cx, unsigned argc, JS::Value* vp) {
  auto args = JS::CallArgsFromVp(argc, vp);
  JS::RootedValue callback(cx, args.get(0));
  JS::RootedValue receiver(cx, args.thisv());
  if (!callback.isObject() && receiver.isObject()) {
    JS::RootedObject object(cx, &receiver.toObject());
    if (!JS_GetProperty(cx, object, "callback", &callback)) return false;
  }
  // Native ABI permits writing the result before invoking user code. The
  // regression must observe the saved callee, not this overwritten Value.
  args.rval().set(receiver);
  JS::RootedValue ignored(cx);
  return JS::Call(cx, receiver, callback, JS::HandleValueArray::empty(), &ignored);
}

bool InstallNativeInvocationTestFunctions(JSContext* cx, JSObject* global) {
  if (!cx || !global) return false;
  JS::RootedObject object(cx, global);
  return JS_DefineFunction(cx, object, "readNativeInvocationForTest", ReadNativeInvocationForTest, 3, 0) &&
         JS_DefineFunction(cx, object, "nativeResultBeforeCallbackForTest", NativeResultBeforeCallbackForTest, 1, 0);
}

void ConfigureNativeInvocationTestTier(JSContext* cx, uint32_t tier) {
  JS_SetGlobalJitCompilerOption(cx, JSJITCOMPILER_ION_ENABLE, tier >= 2);
  JS_SetGlobalJitCompilerOption(cx, JSJITCOMPILER_BASELINE_ENABLE, tier >= 1);
  JS_SetGlobalJitCompilerOption(cx, JSJITCOMPILER_BASELINE_INTERPRETER_ENABLE, tier >= 1);
  JS_SetGlobalJitCompilerOption(cx, JSJITCOMPILER_BASELINE_WARMUP_TRIGGER, 10);
  JS_SetGlobalJitCompilerOption(cx, JSJITCOMPILER_ION_NORMAL_WARMUP_TRIGGER, 100);
  JS_SetGlobalJitCompilerOption(cx, JSJITCOMPILER_OFFTHREAD_COMPILATION_ENABLE, 0);
}
#endif

// Embedding-only regression access; no function is installed in page realms.
// The caller roots both the error and output Value across the native operation.
bool ReadNativeErrorCapturedFrameValue(JSContext* cx, JSObject* error,
                                       uint32_t index, uint32_t field,
                                       JS::Value* output);

#ifndef RUST_BINDGEN
bool ReadNativeErrorCapturedFrameValue(JSContext* cx, JSObject* error,
                                       uint32_t index, uint32_t field,
                                       JS::Value* output) {
  if (!cx || !error || !output) {
    return false;
  }
  JS::RootedObject receiver(cx, error);
  JS::RootedValue result(cx);
  if (!js::ReadNativeErrorStackFrameValue(cx, receiver, index, field, &result)) {
    return false;
  }
  *output = result;
  return true;
}
#endif

// An embedding result, not a mirror of any private engine object layout.
// The caller keeps the function rooted and roots both strings before any GC.
struct ScriptedFunctionSourceMetadata {
  const char* filename;
  JSString* function_name;
  int64_t source_start;
  JSString* source_url;
};

ScriptedFunctionSourceMetadata GetScriptedFunctionSourceMetadata(
    JSContext* cx, JSFunction* function);

#ifndef RUST_BINDGEN
ScriptedFunctionSourceMetadata GetScriptedFunctionSourceMetadata(
    JSContext* cx, JSFunction* function) {
  ScriptedFunctionSourceMetadata metadata{nullptr, nullptr, -1, nullptr};
  if (!cx || !function) {
    return metadata;
  }
  JS::RootedFunction rooted_function(cx, function);
  if (!rooted_function->hasBaseScript()) {
    return metadata;
  }
  const js::BaseScript* script = rooted_function->baseScript();
  if (!script) {
    return metadata;
  }
  // Lazy and compiled functions already retain these native source fields.
  // Reading them requires neither delazification nor author-property access.
  metadata.filename = script->filename();
  js::ScriptSource* source = script->scriptSource();
  const uint32_t native_start = script->sourceStart();
  const bool has_cached_position = script->hasCachedUtf16SourceStart();
  const uint32_t cached_position =
      has_cached_position ? script->cachedUtf16SourceStart() : 0;
  // Use the compiler's actual source directive, not text parsed from a
  // decorated eval filename. Root the new string across source recovery;
  // the embedding roots both returned strings before another GC operation.
  JS::RootedString source_url(cx);
  JS::RootedString name(cx);
  // Performance source identity comes from the compiler's shared function,
  // not a runtime clone whose ordinary name may have been inferred from an
  // evaluated computed property. Keep normal Function.name semantics intact.
  JS::RootedFunction compiler_function(
      cx, rooted_function->maybeCanonicalFunction());
  if (!script->mutedErrors()) {
    if (compiler_function) {
      name = compiler_function->fullExplicitOrInferredName();
    }
  }
  if (source->hasDisplayURL()) {
    source_url = JS_NewUCStringCopyZ(cx, source->displayURL());
    if (!source_url) {
      return metadata;
    }
  }
  if (!rooted_function->baseScript()->mutedErrors()) {
    // Compiler-inferred names belong to the function; debugger guesses do not.
    // Keep the atom rooted while a compressed source buffer may be recovered.
    // SourceExtent uses the source buffer's native code units: UTF-8 bytes
    // for UTF-8 input and UTF-16 units for two-byte input. The Web API requires
    // UTF-16 units regardless of that internal representation. Normalize the
    // actual stored text with the engine's source reader; never
    // parse Function.toString or apply a constant observed in a fixture.
    js::ScriptSource::DataReader reader(source);
    if (has_cached_position) {
      metadata.source_start = cached_position;
    } else if (reader.hasSourceText()) {
      uint32_t position;
      if (!reader->utf16SourcePosition(cx, native_start, &position)) {
        return metadata;
      }
      metadata.source_start = position;
      // Source recovery may GC. Reacquire the current script through the
      // rooted function instead of writing through the earlier raw pointer.
      // Do not cache missing-source or allocation failures as a permanent -1.
      rooted_function->baseScript()->setCachedUtf16SourceStart(
          uint32_t(metadata.source_start));
    }
    metadata.function_name = name;
  }
  metadata.source_url = source_url;
  return metadata;
}
#endif

JSPrincipals* CreateRustJSPrincipals(const JSPrincipalsCallbacks& callbacks,
                                     void* privateData) {
  return new RustJSPrincipals(callbacks, privateData);
}

void DestroyRustJSPrincipals(JSPrincipals* principals) {
  delete static_cast<RustJSPrincipals*>(principals);
}

void* GetRustJSPrincipalsPrivate(JSPrincipals* principals) {
  return principals
             ? static_cast<RustJSPrincipals*>(principals)->getPrivateData()
             : nullptr;
}

bool InvokeGetOwnPropertyDescriptor(
    const void* handler, JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
    JS::MutableHandle<JS::PropertyDescriptor> desc, bool* isNone) {
  JS::Rooted<mozilla::Maybe<JS::PropertyDescriptor>> mpd(cx);
  bool result = static_cast<const js::BaseProxyHandler*>(handler)
                    ->getOwnPropertyDescriptor(cx, proxy, id, &mpd);
  *isNone = mpd.isNothing();
  if (!*isNone) {
    desc.set(*mpd);
  }
  return result;
}

bool InvokeHasOwn(const void* handler, JSContext* cx, JS::HandleObject proxy,
                  JS::HandleId id, bool* bp) {
  return static_cast<const js::BaseProxyHandler*>(handler)->hasOwn(cx, proxy,
                                                                   id, bp);
}

const JSJitInfo* RUST_FUNCTION_VALUE_TO_JITINFO(JS::Value v) {
  return FUNCTION_VALUE_TO_JITINFO(v);
}

bool CallJitGetterOp(const JSJitInfo* info, JSContext* cx,
                     JS::HandleObject thisObj, void* specializedThis,
                     unsigned argc, JS::Value* vp) {
  JS::CallArgs args = JS::CallArgsFromVp(argc, vp);
  return info->getter(cx, thisObj, specializedThis, JSJitGetterCallArgs(args));
}

// https://searchfox.org/firefox-main/rev/45e3c8634099e0f57fa0e7660dba85580a5dd8e7/dom/bindings/BindingUtils.cpp#3242
bool CallJitSetterOp(const JSJitInfo* info, JSContext* cx,
                     JS::HandleObject thisObj, void* specializedThis,
                     unsigned argc, JS::Value* vp) {
  JS::CallArgs args = JS::CallArgsFromVp(argc, vp);
  // https://webidl.spec.whatwg.org/#dfn-attribute-setter
  //
  // Step 4.1.  Let |V| be <emu-val>undefined</emu-val>.
  // Step 4.2.  If any arguments were passed, then set |V| to the value of the
  //            first argument passed.
  if (args.length() == 0) {
    JS::Rooted<JS::Value> undef(cx);
    return info->setter(cx, thisObj, specializedThis,
                        JSJitSetterCallArgs(&undef));
  } else {
    return info->setter(cx, thisObj, specializedThis,
                        JSJitSetterCallArgs(args));
  }
}

bool CallJitMethodOp(const JSJitInfo* info, JSContext* cx,
                     JS::HandleObject thisObj, void* specializedThis,
                     uint32_t argc, JS::Value* vp) {
  JS::CallArgs args = JS::CallArgsFromVp(argc, vp);
  return info->method(cx, thisObj, specializedThis, JSJitMethodCallArgs(args));
}

const void* CreateProxyHandler(const ProxyTraps* aTraps, const void* aExtra) {
  return new BaseProxyHandler(*aTraps, aExtra);
}

const void* CreateForwardingProxyHandler(const ProxyTraps* aTraps,
                                         const void* aExtra) {
  return new ForwardingProxyHandler(*aTraps, aExtra);
}

const void* CreateWrapperProxyHandler(const ProxyTraps* aTraps) {
  return new WrapperProxyHandler(*aTraps);
}

void DeleteWrapperProxyHandler(const void* handler) {
  delete static_cast<const WrapperProxyHandler*>(handler);
}

const void* GetCrossCompartmentWrapper() {
  return &js::CrossCompartmentWrapper::singleton;
}

const void* GetSecurityWrapper() {
  return &js::CrossCompartmentSecurityWrapper::singleton;
}

void DeleteCompileOptions(JS::ReadOnlyCompileOptions* aOpts) {
  delete static_cast<JS::OwningCompileOptions*>(aOpts);
}

// Set the column of the first character of a program, which is 1 for the first
// one of a line.
void Servo_SetCompileOptionsColumn(JS::ReadOnlyCompileOptions* options,
                                   uint32_t column) {
  options->column = JS::ColumnNumberOneOrigin(column);
}

JS::ReadOnlyCompileOptions* NewCompileOptions(JSContext* aCx, const char* aFile,
                                              unsigned aLine) {
  JS::CompileOptions opts(aCx);
  opts.setFileAndLine(aFile, aLine);

  JS::OwningCompileOptions* owned = new JS::OwningCompileOptions(aCx);
  if (!owned) {
    return nullptr;
  }

  if (!owned->copy(aCx, opts)) {
    DeleteCompileOptions(owned);
    return nullptr;
  }

  return owned;
}

JS::OwningCompileOptions* OwningCompileOptions_for_fc(
    JS::FrontendContext* fc, const JS::ReadOnlyCompileOptions& rhs) {
  JS::OwningCompileOptions* oco = new JS::OwningCompileOptions(
      JS::OwningCompileOptions::ForFrontendContext());
  if (!oco->copy(fc, rhs)) {
    return nullptr;
  }
  return oco;
}

void CompileGlobalScriptToStencil_C(
    JS::FrontendContext* fc, const JS::ReadOnlyCompileOptions& options,
    JS::SourceText<mozilla::Utf8Unit>& srcBuf,
    already_AddRefed<JS::Stencil>* out_stencil) {
  already_AddRefed<JS::Stencil> stencil =
      JS::CompileGlobalScriptToStencil(fc, options, srcBuf);
  *out_stencil = std::move(stencil);
}

JSObject* NewProxyObject(JSContext* aCx, const void* aHandler,
                         JS::HandleValue aPriv, JSObject* proto,
                         const JSClass* aClass, bool aLazyProto) {
  js::ProxyOptions options;
  if (aClass) {
    options.setClass(aClass);
  }
  options.setLazyProto(aLazyProto);
  return js::NewProxyObject(aCx, (js::BaseProxyHandler*)aHandler, aPriv, proto,
                            options);
}

JSObject* WrapperNew(JSContext* aCx, JS::HandleObject aObj,
                     const void* aHandler, const JSClass* aClass) {
  js::WrapperOptions options;
  if (aClass) {
    options.setClass(aClass);
  }

  return js::Wrapper::New(aCx, aObj, (const js::Wrapper*)aHandler, options);
}

const JSClass WindowProxyClass = PROXY_CLASS_DEF(
    "Proxy", JSCLASS_HAS_RESERVED_SLOTS(
                 js::SwappableProxyReservedSlots)); /* additional class flags */

const JSClass* GetWindowProxyClass() { return &WindowProxyClass; }

JSObject* NewWindowProxy(JSContext* aCx, JS::HandleObject aObj,
                         const void* aHandler) {
  return WrapperNew(aCx, aObj, aHandler, &WindowProxyClass);
}

void GetProxyReservedSlot(JSObject* obj, uint32_t slot, JS::Value* dest) {
  *dest = js::GetProxyReservedSlot(obj, slot);
}

void GetProxyPrivate(JSObject* obj, JS::Value* dest) {
  *dest = js::GetProxyPrivate(obj);
}

void SetProxyReservedSlot(JSObject* obj, uint32_t slot, const JS::Value* val) {
  js::SetProxyReservedSlot(obj, slot, *val);
}

void SetProxyPrivate(JSObject* obj, const JS::Value* expando) {
  js::SetProxyPrivate(obj, *expando);
}

bool RUST_JSID_IS_INT(JS::HandleId id) { return id.isInt(); }

void int_to_jsid(int32_t i, JS::MutableHandleId id) { id.set(jsid::Int(i)); }

int32_t RUST_JSID_TO_INT(JS::HandleId id) { return id.toInt(); }

bool RUST_JSID_IS_STRING(JS::HandleId id) { return id.isString(); }

JSString* RUST_JSID_TO_STRING(JS::HandleId id) { return id.toString(); }

void RUST_SYMBOL_TO_JSID(JS::Symbol* sym, JS::MutableHandleId id) {
  id.set(jsid::Symbol(sym));
}

bool RUST_JSID_IS_VOID(JS::HandleId id) { return id.isVoid(); }

bool SetBuildId(JS::BuildIdCharVector* buildId, const char* chars, size_t len) {
  buildId->clear();
  return buildId->append(chars, len);
}

void RUST_SET_JITINFO(JSFunction* func, const JSJitInfo* info) {
  SET_JITINFO(func, info);
}

void RUST_INTERNED_STRING_TO_JSID(JSContext* cx, JSString* str,
                                  JS::MutableHandleId id) {
  id.set(JS::PropertyKey::fromPinnedString(str));
}

const JSErrorFormatString* RUST_js_GetErrorMessage(void* userRef,
                                                   uint32_t errorNumber) {
  return js::GetErrorMessage(userRef, errorNumber);
}

bool IsProxyHandlerFamily(JSObject* obj) {
  auto family = js::GetProxyHandler(obj)->family();
  return family == &BaseHandlerFamily || family == &ForwardingHandlerFamily;
}

const void* GetProxyHandlerFamily() { return &BaseHandlerFamily; }

const void* GetProxyHandlerExtra(JSObject* obj) {
  const js::BaseProxyHandler* handler = js::GetProxyHandler(obj);
  const void* family = handler->family();
  if (family == &ForwardingHandlerFamily) {
    return static_cast<const ForwardingProxyHandler*>(handler)->getExtra();
  }
  assert(family == &BaseHandlerFamily);
  return static_cast<const BaseProxyHandler*>(handler)->getExtra();
}

const void* GetProxyHandler(JSObject* obj) {
  const js::BaseProxyHandler* handler = js::GetProxyHandler(obj);
  const void* family = handler->family();
  assert(family == &BaseHandlerFamily || family == &ForwardingHandlerFamily);
  return handler;
}

void ReportErrorASCII(JSContext* aCx, const char* aError) {
#ifdef DEBUG
  for (const char* p = aError; *p; ++p) {
    assert(*p != '%');
  }
#endif
  JS_ReportErrorASCII(aCx, "%s", aError);
}

void ReportErrorUTF8(JSContext* aCx, const char* aError) {
#ifdef DEBUG
  for (const char* p = aError; *p; ++p) {
    assert(*p != '%');
  }
#endif
  JS_ReportErrorUTF8(aCx, "%s", aError);
}

bool IsWrapper(JSObject* obj) { return js::IsWrapper(obj); }

JSObject* UnwrapObjectStatic(JSObject* obj) {
  return js::CheckedUnwrapStatic(obj);
}

JSObject* UnwrapObjectDynamic(JSObject* obj, JSContext* cx,
                              bool stopAtWindowProxy) {
  return js::CheckedUnwrapDynamic(obj, cx, stopAtWindowProxy);
}

JSObject* UncheckedUnwrapObject(JSObject* obj, bool stopAtWindowProxy) {
  return js::UncheckedUnwrap(obj, stopAtWindowProxy);
}

JS::PersistentRootedIdVector* CreateRootedIdVector(JSContext* cx) {
  return new JS::PersistentRootedIdVector(cx);
}

void* GetIdVectorAddress(JS::PersistentRootedIdVector* v) {
  return v->address();
}

const jsid* SliceRootedIdVector(const JS::PersistentRootedIdVector* v,
                                size_t* length) {
  *length = v->length();
  return v->begin();
}

bool AppendToIdVector(JS::MutableHandleIdVector v, JS::HandleId id) {
  return v.append(id.get());
}

void DestroyRootedIdVector(JS::PersistentRootedIdVector* v) { delete v; }

JS::PersistentRootedObjectVector* CreateRootedObjectVector(JSContext* aCx) {
  JS::PersistentRootedObjectVector* vec =
      new JS::PersistentRootedObjectVector(aCx);
  return vec;
}

void* GetObjectVectorAddress(JS::PersistentRootedObjectVector* v) {
  return v->address();
}

bool AppendToRootedObjectVector(JS::PersistentRootedObjectVector* v,
                                JSObject* obj) {
  return v->append(obj);
}

void DeleteRootedObjectVector(JS::PersistentRootedObjectVector* v) { delete v; }

#if defined(__linux__) || defined(__wasi__)
#  include <malloc.h>
#elif defined(__FreeBSD__)
#  include <malloc_np.h>
#elif defined(__APPLE__)
#  include <malloc/malloc.h>
#elif defined(__MINGW32__) || defined(__MINGW64__)
// nothing needed here
#elif defined(_MSC_VER)
// nothing needed here
#else
#  error "unsupported platform"
#endif

// SpiderMonkey-in-Rust currently uses system malloc, not jemalloc.
static size_t MallocSizeOf(const void* aPtr) {
  // Passing a null pointer to `_msize` ends the process through the invalid
  // parameter handler.
  if (!aPtr) {
    return 0;
  }

#if defined(__linux__) || defined(__wasi__) || defined(__FreeBSD__)
  return malloc_usable_size((void*)aPtr);
#elif defined(__APPLE__)
  return malloc_size((void*)aPtr);
#elif defined(__MINGW32__) || defined(__MINGW64__)
  return _msize((void*)aPtr);
#elif defined(_MSC_VER)
  return _msize((void*)aPtr);
#else
#  error "unsupported platform"
#endif
}

bool CollectServoSizes(JSContext* cx, JS::ServoSizes* sizes, GetSize gs) {
  mozilla::PodZero(sizes);

  ServoDOMVisitor sdv(gs, ShouldMeasureObject);

  return JS::AddServoSizeOf(cx, MallocSizeOf, &sdv, sizes);
}

void InitializeMemoryReporter(WantToMeasure wtm) { gWantToMeasure = wtm; }

// Expose templated functions for tracing

void CallValueTracer(JSTracer* trc, JS::Heap<JS::Value>* valuep,
                     const char* name) {
  JS::TraceEdge(trc, valuep, name);
}

void CallIdTracer(JSTracer* trc, JS::Heap<jsid>* idp, const char* name) {
  JS::TraceEdge(trc, idp, name);
}

void CallObjectTracer(JSTracer* trc, JS::Heap<JSObject*>* objp,
                      const char* name) {
  JS::TraceEdge(trc, objp, name);
}

void CallStringTracer(JSTracer* trc, JS::Heap<JSString*>* strp,
                      const char* name) {
  JS::TraceEdge(trc, strp, name);
}

void CallSymbolTracer(JSTracer* trc, JS::Heap<JS::Symbol*>* bip,
                      const char* name) {
  JS::TraceEdge(trc, bip, name);
}

void CallBigIntTracer(JSTracer* trc, JS::Heap<JS::BigInt*>* bip,
                      const char* name) {
  JS::TraceEdge(trc, bip, name);
}

void CallScriptTracer(JSTracer* trc, JS::Heap<JSScript*>* scriptp,
                      const char* name) {
  JS::TraceEdge(trc, scriptp, name);
}

void CallFunctionTracer(JSTracer* trc, JS::Heap<JSFunction*>* funp,
                        const char* name) {
  JS::TraceEdge(trc, funp, name);
}

void CallUnbarrieredObjectTracer(JSTracer* trc, JSObject** objp,
                                 const char* name) {
  js::UnsafeTraceManuallyBarrieredEdge(trc, objp, name);
}

void CallObjectRootTracer(JSTracer* trc, JSObject** objp, const char* name) {
  JS::TraceRoot(trc, objp, name);
}

void CallValueRootTracer(JSTracer* trc, JS::Value* valp, const char* name) {
  JS::TraceRoot(trc, valp, name);
}

void CallPropertyDescriptorTracer(JSTracer* trc, JS::PropertyDescriptor* desc) {
  desc->trace(trc);
}

bool IsDebugBuild() {
#ifdef JS_DEBUG
  return true;
#else
  return false;
#endif
}

#define JS_DEFINE_DATA_AND_LENGTH_ACCESSOR(Type, type)                    \
  void Get##Type##ArrayLengthAndData(JSObject* obj, size_t* length,       \
                                     bool* isSharedMemory, type** data) { \
    js::Get##Type##ArrayLengthAndData(obj, length, isSharedMemory, data); \
  }

JS_DEFINE_DATA_AND_LENGTH_ACCESSOR(Int8, int8_t)
JS_DEFINE_DATA_AND_LENGTH_ACCESSOR(Uint8, uint8_t)
JS_DEFINE_DATA_AND_LENGTH_ACCESSOR(Uint8Clamped, uint8_t)
JS_DEFINE_DATA_AND_LENGTH_ACCESSOR(Int16, int16_t)
JS_DEFINE_DATA_AND_LENGTH_ACCESSOR(Uint16, uint16_t)
JS_DEFINE_DATA_AND_LENGTH_ACCESSOR(Int32, int32_t)
JS_DEFINE_DATA_AND_LENGTH_ACCESSOR(Uint32, uint32_t)
JS_DEFINE_DATA_AND_LENGTH_ACCESSOR(Float32, float)
JS_DEFINE_DATA_AND_LENGTH_ACCESSOR(Float64, double)

#undef JS_DEFINE_DATA_AND_LENGTH_ACCESSOR

JSAutoStructuredCloneBuffer* NewJSAutoStructuredCloneBuffer(
    JS::StructuredCloneScope scope,
    const JSStructuredCloneCallbacks* callbacks) {
  return js_new<JSAutoStructuredCloneBuffer>(scope, callbacks, nullptr);
}

void DeleteJSAutoStructuredCloneBuffer(JSAutoStructuredCloneBuffer* buf) {
  js_delete(buf);
}

size_t GetLengthOfJSStructuredCloneData(JSStructuredCloneData* data) {
  assert(data != nullptr);
  return data->Size();
}

void CopyJSStructuredCloneData(JSStructuredCloneData* src, uint8_t* dest) {
  assert(src != nullptr);
  assert(dest != nullptr);

  size_t bytes_copied = 0;

  src->ForEachDataChunk([&](const char* aData, size_t aSize) {
    memcpy(dest + bytes_copied, aData, aSize);
    bytes_copied += aSize;
    return true;
  });
}

bool WriteBytesToJSStructuredCloneData(const uint8_t* src, size_t len,
                                       JSStructuredCloneData* dest) {
  assert(src != nullptr);
  assert(dest != nullptr);

  return dest->AppendBytes(reinterpret_cast<const char*>(src), len);
}

// MSVC uses a different calling convention for functions
// that return non-POD values. Unfortunately, this includes anything
// with a constructor, such as JS::Value and JS::RegExpFlags, so we
// can't call these from Rust. These wrapper functions are only here
// to ensure the calling convention is right.
// https://web.archive.org/web/20180929193700/https://mozilla.logbot.info/jsapi/20180622#c14918658

void JS_DequeueNextMicroTask(JSContext* cx,
                             JS::MutableHandle<JS::GenericMicroTask> task) {
  task.set(JS::DequeueNextMicroTask(cx));
}

void JS_GetPromiseResult(JS::HandleObject promise,
                         JS::MutableHandleValue dest) {
  dest.set(JS::GetPromiseResult(promise));
}

void JS_GetScriptPrivate(JSScript* script, JS::MutableHandleValue dest) {
  dest.set(JS::GetScriptPrivate(script));
}

void JS_GetModulePrivate(JSObject* module, JS::MutableHandleValue dest) {
  dest.set(JS::GetModulePrivate(module));
}

void JS_GetScriptedCallerPrivate(JSContext* cx, JS::MutableHandleValue dest) {
  dest.set(JS::GetScriptedCallerPrivate(cx));
}

void JS_GetNaNValue(JSContext* cx, JS::Value* dest) { *dest = JS::NaNValue(); }

void JS_GetPositiveInfinityValue(JSContext* cx, JS::Value* dest) {
  *dest = JS::InfinityValue();
}

void JS_GetEmptyStringValue(JSContext* cx, JS::Value* dest) {
  *dest = JS_GetEmptyStringValue(cx);
}

void JS_GetReservedSlot(JSObject* obj, uint32_t index, JS::Value* dest) {
  *dest = JS::GetReservedSlot(obj, index);
}

void JS_GetRegExpFlags(JSContext* cx, JS::HandleObject obj,
                       JS::RegExpFlags* flags) {
  *flags = JS::GetRegExpFlags(cx, obj);
}

// keep this in sync with EncodedStringCallback in glue.rs
typedef void (*EncodedStringCallback)(const char*);

void EncodeStringToUTF8(JSContext* cx, JS::HandleString str,
                        EncodedStringCallback cb) {
  JS::UniqueChars chars = JS_EncodeStringToUTF8(cx, str);
  cb(chars.get());
}

JSString* JS_ForgetStringLinearness(JSLinearString* str) {
  return JS_FORGET_STRING_LINEARNESS(str);
}

RustJobQueue* CreateJobQueue(const JobQueueTraps* aTraps) {
  return new RustJobQueue(*aTraps);
}

void DeleteJobQueue(RustJobQueue* queue) { delete queue; }

JSExternalStringCallbacks* CreateJSExternalStringCallbacks(
    const JSExternalStringCallbacksTraps* aTraps, void* privateData) {
  return new RustJSExternalStringCallbacks(*aTraps, privateData);
}

void DeleteJSExternalStringCallbacks(JSExternalStringCallbacks* callbacks) {
  delete static_cast<RustJSExternalStringCallbacks*>(callbacks);
}

struct DispatchablePointer {
  js::UniquePtr<JS::Dispatchable> ptr;
};

// The Galileo ABI sentinel is deliberately a link-time symbol rather than a
// header-only constant. A consumer built with these bindings cannot silently
// link an upstream libjsglue archive that predates the Galileo entry points.
uint32_t GalileoMozjsGlueAbi_153_9_2() { return 0x00990902; }

// Query an object's immutable realm policy without invoking script or unwrapping it.
bool Servo_UsesCompactNativeFunctionSource(JSObject* object);

#ifndef RUST_BINDGEN
bool Servo_UsesCompactNativeFunctionSource(JSObject* object) {
  if (!object) {
    return false;
  }
  JS::Realm* realm = JS::GetObjectRealmOrNull(object);
  return realm && JS::RealmCreationOptionsRef(realm).compactNativeFunctionSource();
}
#endif

// Likewise for a realm its embedding presents as Chromium itself.
bool Servo_UsesChromiumProfile(JSObject* object);

#ifndef RUST_BINDGEN
bool Servo_UsesChromiumProfile(JSObject* object) {
  if (!object) {
    return false;
  }
  JS::Realm* realm = JS::GetObjectRealmOrNull(object);
  return realm && JS::RealmCreationOptionsRef(realm).chromiumProfile();
}
#endif

// What Chrome tells a page's error handlers about the pending exception, which
// is no longer pending then. |url| is null for the page's own.
bool Servo_TakeChromiumException(JSContext* cx,
                                 JS::MutableHandleValue exception,
                                 JS::MutableHandleString message,
                                 JS::MutableHandleString url, uint32_t* line,
                                 uint32_t* column);

#ifndef RUST_BINDGEN
bool Servo_TakeChromiumException(JSContext* cx,
                                 JS::MutableHandleValue exception,
                                 JS::MutableHandleString message,
                                 JS::MutableHandleString url, uint32_t* line,
                                 uint32_t* column) {
  JS::ExceptionStack thrown(cx);
  if (!JS::StealPendingExceptionStack(cx, &thrown)) {
    return false;
  }
  exception.set(thrown.exception());
  JS::RootedObject stack(cx, thrown.stack());
  return js::DescribeChromiumException(cx, exception, stack, true, message, url,
                                       line, column);
}
#endif

// The same for an exception that isn't thrown.
bool Servo_DescribeChromiumException(JSContext* cx, JS::HandleValue exception,
                                     JS::MutableHandleString message,
                                     JS::MutableHandleString url,
                                     uint32_t* line, uint32_t* column);

#ifndef RUST_BINDGEN
bool Servo_DescribeChromiumException(JSContext* cx, JS::HandleValue exception,
                                     JS::MutableHandleString message,
                                     JS::MutableHandleString url,
                                     uint32_t* line, uint32_t* column) {
  JS::RootedObject stack(cx);
  return JS::CaptureCurrentStack(
             cx, &stack, JS::StackCapture(JS::FirstSubsumedFrame(cx, true))) &&
         js::DescribeChromiumException(cx, exception, stack, false, message,
                                       url, line, column);
}
#endif

// Take the pending exception and where it was thrown, which can be null, and
// make both pending again.
bool Servo_StealPendingException(JSContext* cx,
                                 JS::MutableHandleValue exception,
                                 JS::MutableHandleObject stack);
void Servo_RestorePendingException(JSContext* cx, JS::HandleValue exception,
                                   JS::HandleObject stack);

#ifndef RUST_BINDGEN
bool Servo_StealPendingException(JSContext* cx,
                                 JS::MutableHandleValue exception,
                                 JS::MutableHandleObject stack) {
  JS::ExceptionStack thrown(cx);
  if (!JS::StealPendingExceptionStack(cx, &thrown)) {
    return false;
  }
  exception.set(thrown.exception());
  stack.set(thrown.stack());
  return true;
}

void Servo_RestorePendingException(JSContext* cx, JS::HandleValue exception,
                                   JS::HandleObject stack) {
  JS::ExceptionStack thrown(cx, exception, stack);
  JS::SetPendingExceptionStack(cx, thrown);
}
#endif

// The address of the youngest activation of a script, or null.
const void* Servo_YoungestActivation(JSContext* cx);

#ifndef RUST_BINDGEN
const void* Servo_YoungestActivation(JSContext* cx) {
  return js::YoungestActivation(cx);
}
#endif

// What a DOM operation adds to the messages of errors. See
// js::ChromiumErrorContextCallback.
typedef bool (*Servo_ErrorContextCallback)(JSContext* cx,
                                           const void* activation,
                                           JS::MutableHandleString context);
void Servo_SetErrorContextCallback(JSContext* cx,
                                   Servo_ErrorContextCallback callback);

#ifndef RUST_BINDGEN
void Servo_SetErrorContextCallback(JSContext* cx,
                                   Servo_ErrorContextCallback callback) {
  js::SetChromiumErrorContextCallback(cx, callback);
}
#endif

// Throw a TypeError or a RangeError with |message|. If there is a |detail|, that
// is what its stack begins with, and |message| is complete.
void Servo_ThrowErrorInContext(JSContext* cx, bool isRangeError,
                               JS::HandleString detail,
                               JS::HandleString message);

#ifndef RUST_BINDGEN
void Servo_ThrowErrorInContext(JSContext* cx, bool isRangeError,
                               JS::HandleString detail,
                               JS::HandleString message) {
  js::ThrowChromiumErrorInContext(
      cx, isRangeError ? JSEXN_RANGEERR : JSEXN_TYPEERR, detail, message);
}
#endif

// The size of V8's stack, for realms that present themselves as Chromium.
void Servo_SetChromiumStackSize(JSContext* cx, size_t size);

#ifndef RUST_BINDGEN
void Servo_SetChromiumStackSize(JSContext* cx, size_t size) {
  JS::SetChromiumStackSize(cx, size);
}
#endif

// These opaque frontend objects contain no live JS heap values. The embedding
// owns them exclusively and may move them between threads, but must not access
// one concurrently. Keep the engine initialized throughout their lifetime.
void* Servo_NewFrontendContext() { return JS::NewFrontendContext(); }

void Servo_DeleteFrontendContext(void* frontend) {
  JS::DestroyFrontendContext(static_cast<JS::FrontendContext*>(frontend));
}

// Compile on the calling helper thread, without ever borrowing the page's
// JSContext. Options (including owned filename storage) must remain alive until
// error conversion on the owning script thread. The source is borrowed only
// during this call; SpiderMonkey retains its own script source in the stencil.
void* Servo_CompileFrontendScript(void* frontend,
                                 const JS::ReadOnlyCompileOptions* options,
                                 const char* source, size_t length,
                                 size_t threadStackSize) {
  auto* fc = static_cast<JS::FrontendContext*>(frontend);
  JS::SetNativeStackQuota(fc, JS::ThreadStackQuotaForSize(threadStackSize));
  JS::SourceText<mozilla::Utf8Unit> text;
  if (!text.init(fc, source, length, JS::SourceOwnership::Borrowed)) {
    return nullptr;
  }
  RefPtr<JS::Stencil> stencil = JS::CompileGlobalScriptToStencil(fc, *options, text);
  return stencil.forget().take();
}

// Instantiate only on the page's script thread, in its current realm. This
// preserves compile options and reports native parser errors in that realm.
// The caller must release the stencil and frontend after this function returns.
JSScript* Servo_FinishFrontendScript(JSContext* cx, void* frontend,
                                    const JS::ReadOnlyCompileOptions* options,
                                    void* stencil) {
  auto* fc = static_cast<JS::FrontendContext*>(frontend);
  if (!JS::ConvertFrontendErrorsToRuntimeErrors(cx, fc, *options) || !stencil) {
    return nullptr;
  }
  JS::InstantiateOptions instantiateOptions(*options);
  return JS::InstantiateGlobalStencil(cx, instantiateOptions,
                                      static_cast<JS::Stencil*>(stencil));
}

// Serialize a compiled stencil for an on-disk code cache. This runs on the
// helper thread that compiled it and never touches a JSContext. The bytes are
// handed to `callback` during the call and are not retained. A failure only
// means "do not cache": it leaves no error behind on the frontend context.
typedef void (*Servo_StencilBytesCallback)(void* closure, const uint8_t* data,
                                           size_t length);

bool Servo_EncodeFrontendStencil(void* frontend, void* stencil, void* closure,
                                 Servo_StencilBytesCallback callback) {
  auto* fc = static_cast<JS::FrontendContext*>(frontend);
  if (!stencil || JS::HadFrontendErrors(fc)) {
    return false;
  }
  JS::TranscodeBuffer buffer;
  JS::TranscodeResult result =
      JS::EncodeStencil(fc, static_cast<JS::Stencil*>(stencil), buffer);
  if (result != JS::TranscodeResult::Ok) {
    JS::ClearFrontendErrors(fc);
    return false;
  }
  callback(closure, buffer.begin(), buffer.length());
  return true;
}

// Rebuild a stencil from code-cache bytes on a helper thread. The bytes are
// copied, so the caller may free them after this returns. Returns null when
// the data does not decode (another engine build, truncation, corruption);
// the frontend context is left clean so the caller can compile the source
// with it instead. `data` must be aligned for transcoding (4 bytes).
void* Servo_DecodeFrontendStencil(void* frontend,
                                  const JS::ReadOnlyCompileOptions* options,
                                  const uint8_t* data, size_t length,
                                  size_t threadStackSize) {
  auto* fc = static_cast<JS::FrontendContext*>(frontend);
  if (!data || !JS::IsTranscodingBytecodeAligned(data)) {
    return nullptr;
  }
  JS::SetNativeStackQuota(fc, JS::ThreadStackQuotaForSize(threadStackSize));
  JS::DecodeOptions decodeOptions(*options);
  JS::TranscodeRange range(data, length);
  RefPtr<JS::Stencil> stencil;
  JS::TranscodeResult result =
      JS::DecodeStencil(fc, decodeOptions, range, getter_AddRefs(stencil));
  if (result != JS::TranscodeResult::Ok || !stencil) {
    JS::ClearFrontendErrors(fc);
    return nullptr;
  }
  return stencil.forget().take();
}

void Servo_ReleaseFrontendStencil(void* stencil) {
  if (stencil) {
    JS::StencilRelease(static_cast<JS::Stencil*>(stencil));
  }
}

void Servo_ReleaseFailedDispatchable(DispatchablePointer* dispatchable) {
  if (!dispatchable) {
    return;
  }

  JS::Dispatchable::ReleaseFailedTask(std::move(dispatchable->ptr));
  delete dispatchable;
}

void Servo_EnableWasmPromiseIntegration() {
  JS::Prefs::set_wasm_js_promise_integration(true);
}

// Select V8's behaviour where its legacy Date.parse differs from SpiderMonkey's.
void Servo_SetV8DateParsing(bool enabled) {
  JS::Prefs::set_galileo_v8_date_parse(enabled);
}

bool Servo_SetWasmJSTagEnumerable(JSContext* cx, bool enumerable) {
  if (!cx) {
    return false;
  }

  JS::RootedObject global(cx, JS::CurrentGlobalOrNull(cx));
  if (!global) {
    return false;
  }

  JS::RootedValue wasmValue(cx);
  if (!JS_GetProperty(cx, global, "WebAssembly", &wasmValue) ||
      !wasmValue.isObject()) {
    JS_ClearPendingException(cx);
    return false;
  }

  JS::RootedObject wasm(cx, &wasmValue.toObject());
  JS::RootedValue tagValue(cx);
  if (!JS_GetProperty(cx, wasm, "JSTag", &tagValue)) {
    JS_ClearPendingException(cx);
    return false;
  }

  // JSTag is absent when exception references are unavailable. In that case
  // there is nothing to configure and no compatibility failure to report.
  if (!tagValue.isObject()) {
    return true;
  }

  unsigned attrs = JSPROP_READONLY;
  if (enumerable) {
    attrs |= JSPROP_ENUMERATE;
  }
  return JS_DefineProperty(cx, wasm, "JSTag", tagValue, attrs);
}

bool Servo_InvokeProxyGetOwnPropertyDescriptor(
    JSContext* cx, JS::HandleObject proxy, JS::HandleId id,
    JS::MutableHandle<JS::PropertyDescriptor> desc, bool* isNone) {
  if (!cx || !isNone) {
    return false;
  }

  JS::Rooted<mozilla::Maybe<JS::PropertyDescriptor>> maybeDesc(cx);
  const js::BaseProxyHandler* handler = js::GetProxyHandler(proxy);
  const bool result =
      handler->getOwnPropertyDescriptor(cx, proxy, id, &maybeDesc);
  *isNone = maybeDesc.isNothing();
  if (!*isNone) {
    desc.set(*maybeDesc);
  }
  return result;
}

bool Servo_NukeRealmWrappers(JSContext* cx, JSObject* targetGlobal) {
  if (!cx || !targetGlobal) {
    return false;
  }

  JS::Realm* target = JS::GetObjectRealmOrNull(targetGlobal);
  if (!target) {
    return false;
  }

  return js::NukeCrossCompartmentWrappers(cx, js::AllCompartments(), target,
                                          js::NukeWindowReferences,
                                          js::NukeAllReferences);
}

bool Servo_PrepareObjectZoneForGC(JSContext* cx, JSObject* targetGlobal) {
  if (!cx || !targetGlobal) {
    return false;
  }

  JS::PrepareZoneForGC(cx, JS::GetObjectZone(targetGlobal));
  return true;
}

bool Servo_CancelOffThreadCompilesForObject(JSContext* cx,
                                            JSObject* targetGlobal);

#ifndef RUST_BINDGEN
bool Servo_CancelOffThreadCompilesForObject(JSContext* cx,
                                            JSObject* targetGlobal) {
  if (!cx || !targetGlobal) {
    return false;
  }

  JS::Zone* zone = JS::GetObjectZone(targetGlobal);
  js::CompilationSelector selector(zone);
  js::CancelOffThreadBaselineCompile(selector);
  js::CancelOffThreadIonCompile(selector);
  return true;
}
#endif

// WebAssembly JS API, "create a host function": calling a JavaScript import
// from WebAssembly prepares to run script with the settings object of the
// callee's realm. SpiderMonkey performs that call without notifying the
// embedding, so recover the realm from the stack: find the innermost
// WebAssembly frame that called into script and return the global of the
// scripted frame it called. Returns null when no such call is on the stack.
JSObject* Servo_GetWasmHostFunctionEntryGlobal(JSContext* cx);

#ifndef RUST_BINDGEN
JSObject* Servo_GetWasmHostFunctionEntryGlobal(JSContext* cx) {
  if (!cx) {
    return nullptr;
  }

  JS::Realm* callee = nullptr;
  for (js::NonBuiltinFrameIter iter(cx); !iter.done(); ++iter) {
    if (iter.isWasm()) {
      if (callee) {
        return JS::GetRealmGlobalOrNull(callee);
      }
      continue;
    }
    callee = iter.realm();
  }
  return nullptr;
}
#endif

typedef bool (*RustDispatchToEventLoopCallback)(void* closure,
                                                DispatchablePointer* ptr);

struct EventLoopCallbackData {
  RustDispatchToEventLoopCallback dispatchCallback;
  void* closure;
};

bool DispatchToEventLoop(void* closure,
                         js::UniquePtr<JS::Dispatchable>&& dispatchable) {
  DispatchablePointer* wrapper =
      new DispatchablePointer{std::move(dispatchable)};
  auto data = static_cast<EventLoopCallbackData*>(closure);
  return data->dispatchCallback(data->closure, wrapper);
}

// Atomics.waitAsync with a timeout asks the embedding to run a Dispatchable on the
// JSContext's thread after a delay. There is no timer service on this side of the
// glue, so a detached thread sleeps for the delay and then hands the task to the
// ordinary cross-thread dispatch, which already reports a runtime that is shutting
// down. `closure` is the leaked EventLoopCallbackData, so it outlives the thread.
bool DelayedDispatchToEventLoop(void* closure,
                                js::UniquePtr<JS::Dispatchable>&& dispatchable,
                                uint32_t delay) {
  JS::Dispatchable* raw = dispatchable.release();
  std::thread([closure, raw, delay]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(delay));
    js::UniquePtr<JS::Dispatchable> task(raw);
    DispatchToEventLoop(closure, std::move(task));
  }).detach();
  return true;
}

void SetUpEventLoopDispatch(JSContext* cx,
                            RustDispatchToEventLoopCallback callback,
                            JS::AsyncTaskStartedCallback startedCallback,
                            JS::AsyncTaskFinishedCallback finishedCallback,
                            void* closure) {
  // Intentionally leaked; this data needs to live as long as the JS runtime.
  EventLoopCallbackData* data = new EventLoopCallbackData{
      callback,
      closure,
  };
  JS::InitAsyncTaskCallbacks(cx, DispatchToEventLoop, DelayedDispatchToEventLoop,
                             startedCallback, finishedCallback, data);
}

void DispatchableRun(JSContext* cx, DispatchablePointer* ptr,
                     JS::Dispatchable::MaybeShuttingDown mb) {
  JS::Dispatchable::Run(cx, std::move(ptr->ptr), mb);
  delete ptr;
}

bool StreamConsumerConsumeChunk(JS::StreamConsumer* sc, const uint8_t* begin,
                                size_t length) {
  return sc->consumeChunk(begin, length);
}

void StreamConsumerStreamEnd(JS::StreamConsumer* sc) { sc->streamEnd(); }

void StreamConsumerStreamError(JS::StreamConsumer* sc, size_t errorCode) {
  sc->streamError(errorCode);
}

void StreamConsumerNoteResponseURLs(JS::StreamConsumer* sc,
                                    const char* maybeUrl,
                                    const char* maybeSourceMapUrl) {
  sc->noteResponseURLs(maybeUrl, maybeSourceMapUrl);
}

bool DescribeScriptedCaller(JSContext* cx, StringCallback callback,
                            void* message_target, uint32_t* line,
                            uint32_t* col) {
  JS::AutoFilename filename;
  JS::ColumnNumberOneOrigin column;
  if (!JS::DescribeScriptedCaller(&filename, cx, line, &column)) {
    return false;
  }
  *col = column.oneOriginValue() - 1;
  const char* filename_str = filename.get();
  callback(filename_str, strlen(filename_str), message_target);
  return true;
}

bool PendingExceptionStackInfo(JSContext* cx, StringCallback callback,
                               void* message_target, void* filename_target,
                               uint32_t* line, uint32_t* col,
                               JS::MutableHandleValue dest) {
  JS::ExceptionStack stack(cx);
  JS::ErrorReportBuilder builder(cx);
  if (JS::StealPendingExceptionStack(cx, &stack) &&
      builder.init(cx, stack, JS::ErrorReportBuilder::WithSideEffects)) {
    JSErrorReport* aReport = builder.report();

    if (!aReport || aReport->isWarning()) {
      return false;
    }

    const char* message = aReport->message().c_str();
    if (!message) {
      message = builder.toStringResult().c_str();
    }

    callback(message, strlen(message), message_target);

    const char* filename = aReport->filename.c_str();
    if (filename) {
      callback(filename, strlen(filename), filename_target);
    }

    *line = aReport->lineno;
    *col = aReport->column.oneOriginValue();
    dest.set(stack.exception());

    return true;
  }

  return false;
}

void SetDataPropertyDescriptor(JS::MutableHandle<JS::PropertyDescriptor> desc,
                               JS::HandleValue value, uint32_t attrs) {
  desc.set(JS::PropertyDescriptor::Data(value, attrs));
}

void SetAccessorPropertyDescriptor(
    JS::MutableHandle<JS::PropertyDescriptor> desc, JS::HandleObject getter,
    JS::HandleObject setter, uint32_t attrs) {
  desc.set(JS::PropertyDescriptor::Accessor(getter, setter, attrs));
}

void DumpJSStack(JSContext* cx, bool showArgs, bool showLocals,
                 bool showThisProps) {
  JS::AutoSaveExceptionState state(cx);

  JS::UniqueChars buf =
      JS::FormatStackDump(cx, showArgs, showLocals, showThisProps);

  state.restore();

  printf("%s\n", buf.get());
}

uint32_t StackGCVectorValueLength(
    JS::Handle<JS::StackGCVector<JS::Value>> vec) {
  return vec.length();
}

uint32_t StackGCVectorStringLength(
    JS::Handle<JS::StackGCVector<JSString*>> vec) {
  return vec.length();
}

const JS::Value* StackGCVectorValueAtIndex(
    JS::Handle<JS::StackGCVector<JS::Value>> vec, uint32_t index) {
  return vec.begin() + index;
}

JSString* const* StackGCVectorStringAtIndex(
    JS::Handle<JS::StackGCVector<JSString*>> vec, uint32_t index) {
  return vec.begin() + index;
}

}  // extern "C"
