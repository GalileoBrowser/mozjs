/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef wasm_chromium_h
#define wasm_chromium_h

#include <stdint.h>

#include "js/RootingAPI.h"
#include "js/Utility.h"

class JSAtom;
class JSString;
struct JSContext;

namespace js::wasm {

class BytecodeSource;
class Code;

// What V8 says about a module, for realms that present themselves as Chromium.

// V8's limits where this engine has others.
static constexpr uint64_t ChromiumMaxMemory64Pages = 262144;
static constexpr uint32_t ChromiumMaxMemories = 100000;
static constexpr uint32_t ChromiumMaxTryTableCatches = 65520;

// The hash of the module's bytes, which is part of the name of its script.
uint32_t ChromiumModuleHash(const BytecodeSource& source);

// The name of the script: the URL that the module was streamed from, or
// "wasm://wasm/<name of the module>-<hash>".
JSAtom* ChromiumScriptName(JSContext* cx, const Code& code);

// The names of the module and of a function in the name section, or null.
[[nodiscard]] bool ChromiumNames(JSContext* cx, const Code& code,
                                 uint32_t funcIndex,
                                 JS::MutableHandle<JSString*> moduleName,
                                 JS::MutableHandle<JSString*> functionName);

// The text for the trap |errorNumber| of the youngest frame, or null if V8 has
// none.
const char* ChromiumTrapText(JSContext* cx, unsigned errorNumber);

// The error for bytes whose header, order of sections or sizes of memories and
// tables are wrong, or null.
JS::UniqueChars ChromiumDecodeError(const BytecodeSource& source);

}  // namespace js::wasm

#endif  // wasm_chromium_h
