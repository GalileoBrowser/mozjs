/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
#ifndef vm_NativeCallSite_h
#define vm_NativeCallSite_h
#include "mozilla/Attributes.h"

#include <stdint.h>

#include "js/RootingAPI.h"
namespace js {
// Retain real saved frames and traced live capture data, not parsed strings.
bool BuildNativeCallSites(JSContext* cx, JS::HandleObject stack,
                          JS::MutableHandleObject result);
// The youngest frame that runs code of a page.
struct MOZ_STACK_CLASS NativeScriptFrame {
  explicit NativeScriptFrame(JSContext* cx) : url(cx) {}

  bool isSameScript(const NativeScriptFrame& other) const;

  bool found = false;
  // Empty if the script has no name.
  JS::RootedString url;
  uint32_t sourceId = 0;
  uint32_t line = 0;
  uint32_t column = 0;
};
bool ReadNativeScriptFrame(JSContext* cx, JS::HandleObject stack,
                           NativeScriptFrame* result);

bool FormatNativeErrorStack(JSContext* cx, JS::HandleObject stack,
                            JS::HandleString header, JS::MutableHandleString result);
}
#endif
