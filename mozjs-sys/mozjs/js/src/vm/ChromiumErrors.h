/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * vim: set ts=8 sts=2 et sw=2 tw=80:
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef vm_ChromiumErrors_h
#define vm_ChromiumErrors_h

#include "mozilla/Attributes.h"
#include "mozilla/Range.h"

#include <initializer_list>

#include "js/CallArgs.h"
#include "js/ErrorReport.h"  // JSExnType
#include "js/RootingAPI.h"
#include "js/TypeDecls.h"
#include "js/Utility.h"  // JS::UniqueChars
#include "vm/ThrowMsgKind.h"

class JSFunction;

namespace js {

// Errors of builtin functions and object operations, worded for a realm that
// presents itself as Chromium (RealmCreationOptions::chromiumProfile). The
// texts are what Chrome reports; a page can compare them.

// Whether errors of the current realm are worded like V8's.
bool UsesChromiumErrors(JSContext* cx);

// The characters of |string| for a message. Messages are UTF-8 C strings: this
// encodes also what they can't have, null characters and lone surrogates, in a
// way that DecodeChromiumMessage undoes.
JS::UniqueChars EncodeChromiumMessage(JSContext* cx, JSString* string);

// The same without reporting that there is no memory.
template <typename CharT>
JS::UniqueChars EncodeChromiumMessage(mozilla::Range<const CharT> chars);

// As EncodeChromiumMessage() in a realm that uses Chromium's errors, or else
// UTF-8, where nothing after a null character is seen.
JS::UniqueChars EncodeErrorArgument(JSContext* cx, JSString* string);

// The string for |message|, if anything in it was encoded like that. Returns
// true with a null |result| otherwise.
bool DecodeChromiumMessage(JSContext* cx, const char* message,
                           JS::MutableHandle<JSString*> result);

// Report that what is described by |text|, in which % stands for |value|.
bool ReportChromiumValueError(JSContext* cx, JSExnType type, const char* text,
                              JS::HandleValue value);

// Report |text|, in which each % stands for the next argument. Always returns
// false. A null argument is a failure that was already reported.
bool ReportChromiumError(JSContext* cx, JSExnType type, const char* text,
                         std::initializer_list<const char*> arguments = {});

// A property key as V8 prints it: a string or an index as it is, a symbol as
// Symbol(description).
JS::UniqueChars ChromiumKeyDescription(JSContext* cx, JS::HandleId id);

// The builtin function that runs, for errors that name it but are raised by code
// several builtins share.
class MOZ_RAII AutoChromiumBuiltin {
  const AutoChromiumBuiltin* previous_;
  JS::Rooted<JSObject*> callee_;

 public:
  AutoChromiumBuiltin(JSContext* cx, const JS::CallArgs& args);
  ~AutoChromiumBuiltin();

  // The innermost one of this thread, or null.
  static const AutoChromiumBuiltin* current();

  JSObject* callee() const { return callee_; }
};

// The name of the builtin function that runs, as V8 prints it, for example
// `ArrayBuffer.prototype.slice`. Empty if there is none.
JS::UniqueChars ChromiumRunningBuiltinName(JSContext* cx);

// A builtin was called for an ArrayBuffer that is detached, or for a view that
// is outside of its buffer.
bool ReportChromiumDetachedBuffer(JSContext* cx);

// The number |value| was converted to, or |value| if there was no conversion,
// is not one the builtin takes.
bool ReportChromiumNumberError(JSContext* cx, JSExnType type, const char* text,
                               double number);

// The receiver of |callee|, a builtin function, is not what it takes.
// |fallbackOwner| is used if none of the standard prototypes has |callee|.
bool ReportChromiumIncompatibleReceiver(JSContext* cx,
                                        JS::Handle<JSFunction*> callee,
                                        JS::HandleValue receiver,
                                        const char* fallbackOwner = nullptr);

// The Symbol.iterator property of |object| is |method|, which is neither
// nullish nor a function.
bool ReportChromiumIteratorMethod(JSContext* cx, JS::HandleValue object,
                                  JS::HandleValue method);

// The method |name| of String.prototype was called on null or undefined.
bool ReportChromiumNullStringReceiver(JSContext* cx, const char* name);

// Whether one of the global's standard prototypes or constructors has |callee|.
bool IsChromiumBuiltin(JSContext* cx, JSFunction* callee);

// Report `Array.prototype.map called on null or undefined` for builtin
// functions that say so. |*reported| is false for others.
bool ReportChromiumNullReceiver(JSContext* cx,
                                JS::Handle<JSFunction*> callee,
                                bool* reported);

// A native builtin iterates over its argument, an object whose Symbol.iterator
// property is |method|. That can't be called with |value| for its receiver, or
// returned |value|, which is not an object. |*handled| is false for builtins
// that report it like a loop.
bool ReportChromiumBuiltinItems(JSContext* cx, JS::HandleValue value,
                                JS::HandleValue method, bool* handled);

// The access of the private name |name|, a symbol, of |receiver| at |pc| broke a
// rule.
bool ReportChromiumPrivateError(JSContext* cx, ThrowMsgKind kind,
                                JS::HandleValue name, JS::HandleValue receiver,
                                jsbytecode* pc);

// `#name in object`, and |object| is not one.
bool ReportChromiumPrivateInError(JSContext* cx, JS::HandleValue name,
                                  JS::HandleValue object);

// The current operation assigns to a private method.
bool ReportChromiumPrivateMethodAssignment(JSContext* cx);

// The builtin constructor |name| was called without `new`.
bool ReportChromiumConstructorCall(JSContext* cx, const char* name);

// The name of what constructed |object|, as V8 prints it.
JS::UniqueChars ChromiumConstructorName(JSContext* cx, JS::HandleObject object);

// A builtin function was called with too few arguments. V8 has no error for
// that: it reports what the missing arguments, undefined, lead to.
void ReportChromiumMissingArguments(JSContext* cx, const char* function);

// An error of the self-hosted code that runs, given the arguments of the
// intrinsic that throws. |*handled| is false if V8's wording is the engine's.
bool ReportChromiumSelfHostedError(JSContext* cx, unsigned errorNumber,
                                   const JS::CallArgs& args, bool* handled);

// A loop of a self-hosted builtin got |value|, which is not an object, from an
// iterator. |*handled| is false if the error is that of any other loop.
enum class CheckIsObjectKind : uint8_t;
bool ReportChromiumSelfHostedIteration(JSContext* cx, JS::HandleValue value,
                                       CheckIsObjectKind kind, bool* handled);

}  // namespace js

#endif /* vm_ChromiumErrors_h */
