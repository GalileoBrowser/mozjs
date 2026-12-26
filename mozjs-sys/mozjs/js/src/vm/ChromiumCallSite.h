/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * vim: set ts=8 sts=2 et sw=2 tw=80:
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef vm_ChromiumCallSite_h
#define vm_ChromiumCallSite_h

#include <stdint.h>  // uint8_t

#include "js/TypeDecls.h"
#include "js/Utility.h"  // JS::UniqueChars

namespace js {

// Errors that name the expression they are about, worded for a realm that
// presents itself as Chromium (RealmCreationOptions::chromiumProfile).
//
// V8 does not decompile bytecode for these. It parses the running function
// again, searches the tree for the node at the source position of the failing
// bytecode and prints that node. The outcome is part of what a page can see:
// `(0 , o.x) is not a function`, `(intermediate value)(...) is not a function`
// or a value's type where no node matches. ChromiumCallSite.cpp does the same
// with this engine's parser.

// A value V8 found no expression for: its type, followed by the value of a
// string, number, boolean or null.
JS::UniqueChars ChromiumValueDescription(JSContext* cx, JS::HandleValue v);

// The callee of the current operation, or a value a native function tried to
// call, is not callable or not a constructor. |isTrap| tells that it is the
// trap a proxy has for the current operation.
void ReportChromiumNotCallable(JSContext* cx, JS::HandleValue callee,
                               bool constructing, bool isTrap = false);

// `iterable` has no iterator: `method`, its Symbol.iterator (or
// Symbol.asyncIterator) property, is not callable or could not be read.
void ReportChromiumNotIterable(JSContext* cx, JS::HandleValue iterable,
                               JS::HandleValue method);

// An object pattern, or an update of a computed property, was given null or
// undefined.
void ReportChromiumNotCoercible(JSContext* cx, JS::HandleValue v);

// How a class declares a private name, as far as errors tell.
struct ChromiumPrivateName {
  enum class Kind : uint8_t { Unknown, Field, Method, Accessor };

  Kind kind = Kind::Unknown;
  bool isStatic = false;

  // For example `#a`.
  JS::UniqueChars name;

  // Null if the class has no name of its own.
  JS::UniqueChars className;
};

// Find the declaration of a private name the running function uses, given the
// description of its symbol: `#a`, or the name of the class for a method. A
// method is searched among those the function assigns to if |assigned| is set.
// If the function doesn't use such a name, |result| tells the innermost class
// around it. Returns false, without an exception, if there is nothing to tell.
bool FindChromiumPrivateName(JSContext* cx, const char* description,
                             bool assigned, ChromiumPrivateName& result);

}  // namespace js

#endif /* vm_ChromiumCallSite_h */
