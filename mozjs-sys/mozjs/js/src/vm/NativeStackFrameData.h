/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#ifndef vm_NativeStackFrameData_h
#define vm_NativeStackFrameData_h

#include "vm/NativeObject.h"

namespace js {

class FrameIter;
class ScriptSource;
struct NativeInvocationSnapshot;
struct NativePromiseStackSnapshot;

// Private, per-capture native records. These are not CallSite-shaped JS objects
// or reconstructed stack strings. The live function, receiver and source object
// are GC-traced values, captured before unwinding or asynchronous suspension.
// SavedFrame's public/structured-clone accessors deliberately do not expose them.
class NativeStackFrameData : public NativeObject {
 public:
  static const JSClass class_;
  enum Slots {
    Function, Receiver, SourceObject, Flags, ScriptName, SourceURL,
    // A promise combinator kind (integer), the name of the generator
    // being resumed (atom), or undefined for other invocations.
    BuiltinMetadata, PromiseIndex, SlotCount
  };
  enum Flag : uint32_t {
    HasFunction = 1 << 0,
    Strict = 1 << 1,
    Constructing = 1 << 2,
    Eval = 1 << 3,
    Module = 1 << 4,
    SelfHosted = 1 << 5,
    Wasm = 1 << 6,
    ReceiverUnavailable = 1 << 7,
    UninitializedReceiver = 1 << 8,
    PublicBuiltin = 1 << 9,
    StackTransparent = 1 << 10,
    CppBuiltin = 1 << 11,
    Async = 1 << 12,
    PromiseCombinator = 1 << 13,
  };

  // Preserve why a captured receiver is unavailable without exposing engine
  // sentinel values through public CallSite accessors.
  static uint32_t receiverFlags(const Value& receiver) {
    if (!receiver.isMagic()) return 0;
    uint32_t flags = ReceiverUnavailable;
    // isMagic(why) asserts that *any* magic value has exactly that reason; it
    // is not a predicate for choosing between different sentinel kinds. Live
    // frame rematerialization may legitimately return JS_OPTIMIZED_OUT.
    if (receiver.whyMagic() == JS_UNINITIALIZED_LEXICAL) {
      flags |= UninitializedReceiver;
    }
    return flags;
  }

  static bool capture(JSContext* cx, FrameIter& iter,
                      Handle<JSAtom*> locationSource, MutableHandleObject result);
  static bool isEvalSource(ScriptSource* source);
  // Whether |kind|, which can be null, is what introduces such a source.
  static bool isEvalIntroduction(const char* kind);
  // V8's Object.hasOwn() has another frame, whose receiver is the object. Sets
  // |result| to its record if |iter| is a frame of that function.
  static bool captureInnerHasOwn(JSContext* cx, FrameIter& iter,
                                 HandleObject record,
                                 MutableHandleObject result);
  // V8 goes from a derived class's constructor directly to the next one that a
  // program has written, or that has members to initialize. Whether the frame of
  // |iter| is that of one in between.
  static bool isSkippedConstructor(JSContext* cx, const FrameIter& iter);
  static bool captureBuiltin(JSContext* cx, MutableHandleObject result);
  static bool captureNative(JSContext* cx, const NativeInvocationSnapshot& invocation,
                            MutableHandleObject result);
  static bool capturePromise(JSContext* cx, const NativePromiseStackSnapshot& snapshot,
                            MutableHandleObject result);

  bool hasFlag(Flag flag) const {
    return getReservedSlot(Flags).toInt32() & flag;
  }
};

}  // namespace js
#endif
