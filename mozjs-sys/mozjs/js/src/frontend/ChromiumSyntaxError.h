/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * vim: set ts=8 sts=2 et sw=2 tw=80:
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef frontend_ChromiumSyntaxError_h
#define frontend_ChromiumSyntaxError_h

#include "mozilla/Span.h"

#include <stdint.h>

#include "js/Utility.h"  // JS::UniqueChars

namespace js {

class FrontendContext;

namespace frontend {

// What a program is compiled as.
struct ChromiumProgram {
  enum class Kind : uint8_t {
    Script,
    Module,
    Eval,
    // A direct eval in a function, whose syntax depends on that function.
    FunctionEval,
    // What the Function constructor and its variants make of their arguments.
    DynamicFunction,
    // A function without its last brace, whose body the embedding has given.
    FunctionBody,
  };

  Kind kind = Kind::Script;
  bool isStrict = false;

  // For a dynamic function, where the parenthesis after its parameters is.
  uint32_t parametersEnd = 0;
};

struct ChromiumSyntaxError {
  // UTF-8.
  JS::UniqueChars message;

  uint32_t begin = 0;
  uint32_t end = 0;

  // What a `//# sourceURL=` comment says that V8 has seen by then, or null.
  JS::UniqueChars sourceURL;
};

// Finds the error that V8 reports for |source|, which the engine's parser has
// rejected. This has no say in what is a valid program: it returns false if it
// doesn't find an error, or if it can't tell.
bool FindChromiumSyntaxError(FrontendContext* fc,
                             mozilla::Span<const char16_t> source,
                             const ChromiumProgram& program,
                             ChromiumSyntaxError* error);

}  // namespace frontend
}  // namespace js

#endif  // frontend_ChromiumSyntaxError_h
