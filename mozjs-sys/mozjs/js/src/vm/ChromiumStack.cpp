/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "vm/ChromiumStack.h"

#include <algorithm>

#include "jit/JSJitFrameIter.h"
#include "js/friend/ErrorMessages.h"
#include "js/friend/StackLimits.h"
#include "vm/Activation.h"
#include "vm/ChromiumErrors.h"
#include "vm/FrameIter.h"
#include "vm/JitActivation.h"
#include "vm/JSContext.h"
#include "vm/JSScript.h"

#include "jit/JSJitFrameIter-inl.h"
#include "vm/JSContext-inl.h"
#include "vm/Stack-inl.h"

using namespace js;

// What of the stack the embedder and the outermost call have used. A worker has
// about half of the stack of a document's thread and a simpler event loop.
static size_t EmbedderUse(JSContext* cx) {
  return cx->chromiumStackSize >= DefaultChromiumStackSize ? 8600 : 3200;
}

// A function of the engine that calls a script, without the frame of the
// script. Some need much more.
static constexpr size_t NativeUse = 200;

// A builtin in machine code that calls a script, which is how arrays are
// sorted.
static constexpr size_t TrampolineUse = 330;

// Both engines have the arguments and the receiver on the stack. Our frames
// are otherwise larger than V8's, but for the smallest of optimized code. No
// check is due while less than the first number is used.
static constexpr size_t FirstCheck = 128 * 1024;
static constexpr size_t MaxRatioPercent = 125;

// V8's interpreter and first compiler have seven words before the registers,
// the return address and the receiver among them, and the count of arguments.
// The registers are the variables and what an expression needs. Its optimizing
// compilers keep little.
static size_t FrameUse(JSScript* script, size_t numActualArgs,
                       bool isConstructing, bool isOptimized) {
  if (script->isStackTransparent()) {
    return 0;
  }
  JSFunction* function = script->function();
  size_t words =
      std::max<size_t>(numActualArgs, function ? function->nargs() : 0);
  if (isOptimized) {
    words += 7;
  } else {
    // V8 has neither the callee nor the receiver of a call in registers.
    const size_t slots = script->nslots();
    words += 9 + (slots > 3 ? slots - 2 : 1);
  }

  // What calls them has a frame as well. These numbers were measured.
  if (isConstructing) {
    words += isOptimized ? 9 : 16;
    if (function && function->isDerivedClassConstructor()) {
      words += isOptimized ? 2 : 7;
    }
  } else if (function && function->isGetter()) {
    words += isOptimized ? 10 : 13;
  } else if (function && function->isSetter()) {
    words += 128;
  } else if (function && function->isAsync()) {
    words += 3;
  }
  return words * sizeof(JS::Value);
}

static size_t ScriptUse(JSContext* cx) {
  size_t use = EmbedderUse(cx) + cx->chromiumNativeUse;
  for (ActivationIterator activations(cx); !activations.done();
       ++activations) {
    use += NativeUse;
    if (activations->isInterpreter()) {
      for (InterpreterFrameIterator frames(activations->asInterpreter());
           !frames.done(); ++frames) {
        InterpreterFrame* frame = frames.frame();
        use += FrameUse(frame->script(),
                        frame->isFunctionFrame() ? frame->numActualArgs() : 0,
                        frame->isConstructing(), false);
      }
      continue;
    }
    for (JitFrameIter frames(activations->asJit()); !frames.done(); ++frames) {
      if (frames.isWasm()) {
        use += 8 * sizeof(JS::Value);
        continue;
      }
      const jit::JSJitFrameIter& frame = frames.asJSJit();
      if (frame.isScripted()) {
        const bool isFunction = frame.isFunctionFrame();
        use += FrameUse(frame.script(), isFunction ? frame.numActualArgs() : 0,
                        isFunction && frame.isConstructing(),
                        frame.isIonScripted());
      } else if (frame.isTrampolineNative()) {
        use += TrampolineUse;
      }
    }
  }
  return use;
}

static size_t UsedStack(JSContext* cx) {
  const auto position = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
  const auto base = uintptr_t(cx->nativeStackBase());
  return base > position ? base - position : 0;
}

JS_PUBLIC_API void JS::SetChromiumStackSize(JSContext* cx, size_t size) {
  cx->chromiumStackSize = size;
}

void js::UseChromiumStack(JSContext* cx) {
  if (!cx->chromiumStackCheck) {
    cx->chromiumStackCheck = FirstCheck;
    cx->resetJitStackLimit();
  }
}

void js::ResetChromiumStack(JSContext* cx) {
  if (cx->chromiumStackCheck != FirstCheck) {
    cx->chromiumStackCheck = FirstCheck;
    cx->resetJitStackLimit();
  }
}

bool js::CheckChromiumStack(JSContext* cx) {
  const size_t used = UsedStack(cx);
  if (used < cx->chromiumStackCheck) {
    return true;
  }
  const size_t use = ScriptUse(cx);
  if (use >= cx->chromiumStackSize) {
    ResetChromiumStack(cx);
    return false;
  }
  const size_t left = std::max<size_t>(cx->chromiumStackSize - use, 64);
  cx->chromiumStackCheck = used + left * 100 / MaxRatioPercent;
  cx->resetJitStackLimit();
  return true;
}

AutoChromiumNativeUse::AutoChromiumNativeUse(JSContext* cx, size_t size)
    : cx_(cx), size_(size) {
  cx->chromiumNativeUse += size;
}

AutoChromiumNativeUse::~AutoChromiumNativeUse() {
  cx_->chromiumNativeUse -= size_;
}

bool AutoChromiumNativeUse::check() const {
  // Few recursions get to where it matters.
  if (!cx_->chromiumStackCheck || 
      cx_->chromiumNativeUse < cx_->chromiumStackSize / 2 ||
      ScriptUse(cx_) < cx_->chromiumStackSize) {
    return true;
  }
  ReportOverRecursed(cx_);
  return false;
}

bool js::CheckArgumentCount(JSContext* cx, uint64_t count,
                            bool isConstructing) {
  if (!UsesChromiumErrors(cx)) {
    if (count > ARGS_LENGTH_MAX) {
      JS_ReportErrorNumberASCII(cx, GetErrorMessage, nullptr,
                                JSMSG_TOO_MANY_ARGUMENTS);
      return false;
    }
    return true;
  }
  if (count > UINT32_MAX) {
    return ReportChromiumError(cx, JSEXN_RANGEERR, "Invalid array length", {});
  }
  // What V8 calls has a frame too. A constructor's arguments are there twice.
  constexpr size_t CalleeUse = 2500;
  const uint64_t copies = isConstructing ? 2 : 1;
  if (count > ARGS_LENGTH_MAX ||
      ScriptUse(cx) + CalleeUse + count * copies * sizeof(JS::Value) >
          cx->chromiumStackSize) {
    ReportOverRecursed(cx);
    return false;
  }
  return true;
}
