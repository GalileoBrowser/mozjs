/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef vm_ChromiumStack_h
#define vm_ChromiumStack_h

#include "mozilla/Attributes.h"

#include <stddef.h>
#include <stdint.h>

struct JSContext;

namespace js {

// V8's stack is smaller than that of an embedding of this engine can be, while
// its frames are smaller too. A context that has realms which present
// themselves as Chromium ends a recursion of scripts where V8 would, as far as
// that can be told from the frames.

// V8's stack on 64-bit platforms (--stack-size=984).
static constexpr size_t DefaultChromiumStackSize = 984 * 1024;

// Do that from now on.
void UseChromiumStack(JSContext* cx);

// JIT code has less stack than cx->jitStackLimit, or was interrupted. Returns
// false if V8 had no stack left; doesn't report that. Otherwise the limit is
// set to where the next check is due.
bool CheckChromiumStack(JSContext* cx);

// A recursion or the outermost call has ended; the next one begins anew.
void ResetChromiumStack(JSContext* cx);

// Something that calls scripts and has more on V8's stack than most.
class MOZ_RAII AutoChromiumNativeUse {
  JSContext* cx_;
  size_t size_;

 public:
  AutoChromiumNativeUse(JSContext* cx, size_t size);
  ~AutoChromiumNativeUse();

  // Whether V8 had stack left. Reports an error if not.
  [[nodiscard]] bool check() const;
};

// More arguments than this are checked with the function below.
static constexpr uint64_t MaxUncheckedArguments = 10000;

// Whether a function can be called with |count| arguments, which V8 has on the
// stack. Reports an error if not.
bool CheckArgumentCount(JSContext* cx, uint64_t count, bool isConstructing);

}  // namespace js

#endif  // vm_ChromiumStack_h
