/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * vim: set ts=8 sts=2 et sw=2 tw=80:
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef vm_ChromiumReport_h
#define vm_ChromiumReport_h

#include <stdint.h>

#include "js/ErrorReport.h"  // JSExnType
#include "js/RootingAPI.h"
#include "js/TypeDecls.h"

namespace js {

class ErrorObject;

// What Chrome tells the error handlers of a page about |exception|: the message
// and the place that the handlers get.
//
// |stack| is where the exception was thrown, or null if that isn't known. An
// exception that isn't thrown but handed to the handlers, for example by
// reportError(), is described without running code of the page.
//
// |url| is null if that is the page's own.
bool DescribeChromiumException(JSContext* cx, JS::HandleValue exception,
                               JS::HandleObject stack, bool thrown,
                               JS::MutableHandleString message,
                               JS::MutableHandleString url, uint32_t* line,
                               uint32_t* column);

// The pending exception is about a text that isn't running code: a program that
// can't be compiled or something that isn't JSON. |name| is what the text is
// called and can be null.
bool SetPendingErrorLocation(JSContext* cx, const char* name, uint32_t line,
                             uint32_t column);

// What a DOM operation that runs adds to the message of an error, its context,
// for example `Failed to execute 'append' on 'Element': `, or null. Operations
// that are older than |activation|, the youngest activation of a script, don't
// count. This must not run code of the page.
using ChromiumErrorContextCallback = bool (*)(JSContext* cx,
                                              const void* activation,
                                              JS::MutableHandleString context);
void SetChromiumErrorContextCallback(JSContext* cx,
                                     ChromiumErrorContextCallback callback);

// What that is called with.
const void* YoungestActivation(JSContext* cx);

// The parts of |message|, that of an error which is made now: |detail| is what
// the error's stack begins with, and |full| also has the contexts. An embedder
// can have added those already.
bool SplitChromiumErrorMessage(JSContext* cx, JS::HandleString message,
                               JS::MutableHandleString detail,
                               JS::MutableHandleString full);

// Throw an error with |message|, as if the engine had found it. If there is a
// |detail|, that is what its stack begins with, and |message| is complete.
// Always returns false.
bool ThrowChromiumErrorInContext(JSContext* cx, JSExnType type,
                                 JS::HandleString detail,
                                 JS::HandleString message);

}  // namespace js

#endif /* vm_ChromiumReport_h */
