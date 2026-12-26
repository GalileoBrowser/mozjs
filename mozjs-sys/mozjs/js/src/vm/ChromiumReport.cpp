/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * vim: set ts=8 sts=2 et sw=2 tw=80:
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "vm/ChromiumReport.h"

#include "mozilla/ScopeExit.h"

#include <string.h>

#include "js/Exception.h"
#include "js/friend/ErrorMessages.h"  // JSMSG_*
#include "js/Wrapper.h"
#include "proxy/ScriptedProxyHandler.h"
#include "util/StringBuilder.h"
#include "vm/ChromiumErrors.h"
#include "vm/Compartment.h"
#include "vm/ErrorObject.h"
#include "vm/JSContext.h"
#include "vm/NativeCallSite.h"
#include "vm/NativeErrorStack.h"
#include "vm/SavedFrame.h"
#include "vm/StringType.h"

#include "vm/Compartment-inl.h"
#include "vm/JSContext-inl.h"
#include "vm/JSObject-inl.h"
#include "vm/ObjectOperations-inl.h"
#include "vm/Realm-inl.h"

using namespace js;

// The string that |error| has or inherits as a data property, or else an empty
// one.
static bool ErrorText(JSContext* cx, HandleObject error,
                      Handle<PropertyName*> name, MutableHandleString result) {
  result.set(cx->emptyString());
  RootedId id(cx, NameToId(name));
  RootedObject object(cx, error);
  Rooted<mozilla::Maybe<PropertyDescriptor>> property(cx);
  while (object && object->is<NativeObject>()) {
    if (!GetOwnPropertyDescriptor(cx, object, id, &property)) {
      return false;
    }
    if (property.isSome()) {
      if (property->isDataDescriptor() && property->value().isString()) {
        result.set(property->value().toString());
      }
      return true;
    }
    if (object->hasDynamicPrototype()) {
      return true;
    }
    object = object->staticPrototype();
  }
  return true;
}

static bool DescribeError(JSContext* cx, HandleObject error,
                          MutableHandleString result) {
  RootedString name(cx);
  RootedString message(cx);
  {
    AutoRealm ar(cx, error);
    if (!ErrorText(cx, error, cx->names().name, &name) ||
        !ErrorText(cx, error, cx->names().message, &message)) {
      return false;
    }
  }
  if (!cx->compartment()->wrap(cx, &name) ||
      !cx->compartment()->wrap(cx, &message)) {
    return false;
  }
  JSStringBuilder text(cx);
  if (!text.append(name) ||
      (!name->empty() && !message->empty() && !text.append(": ")) ||
      !text.append(message)) {
    return false;
  }
  result.set(text.finishString());
  return bool(result);
}

static bool DescribeException(JSContext* cx, HandleValue exception,
                              HandleObject object, bool thrown,
                              MutableHandleString result) {
  if (object && object->is<ErrorObject>()) {
    return DescribeError(cx, object, result);
  }
  if (thrown && object && !IsScriptedProxy(object)) {
    // This is a conversion like any other.
    result.set(ToString<CanGC>(cx, exception));
    if (result) {
      return true;
    }
    if (!cx->isExceptionPending() || cx->isThrowingOutOfMemory()) {
      return false;
    }
    cx->clearPendingException();
    result.set(JS_NewStringCopyZ(cx, "exception"));
    return bool(result);
  }
  UniqueChars text = ChromiumReceiverDescription(cx, exception);
  if (!text) {
    return false;
  }
  result.set(nullptr);
  if (!DecodeChromiumMessage(cx, text.get(), result)) {
    return false;
  }
  if (!result) {
    result.set(JS_NewStringCopyUTF8Z(
        cx, JS::ConstUTF8CharsZ(text.get(), strlen(text.get()))));
  }
  return bool(result);
}

bool js::DescribeChromiumException(JSContext* cx, HandleValue exception,
                                   HandleObject stack, bool thrown,
                                   MutableHandleString message,
                                   MutableHandleString url, uint32_t* line,
                                   uint32_t* column) {
  RootedObject object(cx);
  if (exception.isObject()) {
    object = CheckedUnwrapStatic(&exception.toObject());
  }

  // Read this first, since a conversion can run code.
  NativeScriptFrame creation(cx);
  NativeScriptFrame site(cx);
  RootedObject frames(cx, object ? NativeErrorFrames(object) : nullptr);
  if ((frames && !ReadNativeScriptFrame(cx, frames, &creation)) ||
      (stack && !ReadNativeScriptFrame(cx, stack, &site))) {
    return false;
  }

  RootedString name(cx);
  JSObject* thrownAt = stack ? CheckedUnwrapStatic(stack) : nullptr;
  if (object && (!thrown || thrownAt == frames) &&
      GetNativeErrorLocation(object, &name, line, column)) {
    // It wasn't caught and thrown again.
    url.set(name);
  } else {
    // An error tells where it was made if the script that throws it did that.
    const NativeScriptFrame& frame =
        creation.found && !(site.found && !site.isSameScript(creation))
            ? creation
            : site;
    url.set(frame.url);
    *line = frame.line;
    *column = frame.column;
    if (!frame.found || (creation.found && &frame == &site && url->empty())) {
      url.set(nullptr);
    }
    if (object && object->is<ErrorObject>()) {
      JSErrorReport* report = object->as<ErrorObject>().getErrorReport();
      if (report && report->errorNumber == JSMSG_OVER_RECURSED && *line) {
        // There is no room to find the position.
        *line = 1;
        *column = 1;
      }
    }
  }
  if (url && !cx->compartment()->wrap(cx, url)) {
    return false;
  }

  RootedString text(cx);
  if (!DescribeException(cx, exception, object, thrown, &text)) {
    return false;
  }
  RootedString prefix(cx, JS_NewStringCopyZ(cx, "Uncaught "));
  if (!prefix) {
    return false;
  }
  message.set(ConcatStrings<CanGC>(cx, prefix, text));
  return bool(message);
}

bool js::SetPendingErrorLocation(JSContext* cx, const char* name, uint32_t line,
                                 uint32_t column) {
  if (!cx->isExceptionPending() || cx->isThrowingOutOfMemory()) {
    return false;
  }
  RootedValue exception(cx);
  if (!cx->getPendingException(&exception) || !exception.isObject()) {
    return false;
  }
  RootedObject error(cx, CheckedUnwrapStatic(&exception.toObject()));
  if (!error) {
    return false;
  }
  JS::AutoSaveExceptionState state(cx);
  RootedString text(cx);
  if (name && *name) {
    text = JS_NewStringCopyUTF8Z(cx, JS::ConstUTF8CharsZ(name, strlen(name)));
    if (!text) {
      return false;
    }
  }
  AutoRealm ar(cx, error);
  if (text && !cx->compartment()->wrap(cx, &text)) {
    return false;
  }
  SetNativeErrorLocation(error, text, line, column);
  return true;
}

void js::SetChromiumErrorContextCallback(
    JSContext* cx, ChromiumErrorContextCallback callback) {
  cx->chromiumErrorContext = callback;
}

const void* js::YoungestActivation(JSContext* cx) { return cx->activation(); }

// How many characters of |message| are contexts.
static size_t ContextLength(JSLinearString* message) {
  static constexpr const char* Verbs[] = {
      "construct '", "execute '",       "read the '",      "read a named ",
      "set the '",   "set a named ",    "set an indexed ", "read an indexed ",
      "delete a ",   "delete an ",      "enumerate the ",
  };
  static constexpr char Begin[] = "Failed to ";
  const size_t length = message->length();
  auto hasAt = [&](size_t index, const char* text) {
    for (; *text; text++, index++) {
      if (index >= length ||
          message->latin1OrTwoByteChar(index) != char16_t(*text)) {
        return false;
      }
    }
    return true;
  };
  size_t end = 0;
  while (hasAt(end, Begin)) {
    size_t index = end + sizeof(Begin) - 1;
    bool isContext = false;
    for (const char* verb : Verbs) {
      isContext = isContext || hasAt(index, verb);
    }
    while (isContext && index < length && !hasAt(index, "': ")) {
      index++;
    }
    if (!isContext || index >= length) {
      break;
    }
    end = index + 3;
  }
  return end;
}

bool js::SplitChromiumErrorMessage(JSContext* cx, HandleString message,
                                   MutableHandleString detail,
                                   MutableHandleString full) {
  full.set(message);
  if (cx->chromiumErrorContext) {
    RootedString context(cx);
    if (!cx->chromiumErrorContext(cx, cx->activation(), &context)) {
      return false;
    }
    if (context && !context->empty()) {
      bool hasContext = false;
      if (message->length() >= context->length()) {
        JSLinearString* start =
            NewDependentString(cx, message, 0, context->length());
        if (!start || !EqualStrings(cx, start, context, &hasContext)) {
          return false;
        }
      }
      if (!hasContext) {
        full.set(ConcatStrings<CanGC>(cx, context, message));
        if (!full) {
          return false;
        }
      }
    }
  }
  JSLinearString* text = message->ensureLinear(cx);
  if (!text) {
    return false;
  }
  const size_t begin = ContextLength(text);
  detail.set(begin ? NewDependentString(cx, message, begin,
                                        message->length() - begin)
                   : message.get());
  return bool(detail);
}

bool js::ThrowChromiumErrorInContext(JSContext* cx, JSExnType type,
                                     HandleString detail,
                                     HandleString message) {
  UniqueChars text = EncodeChromiumMessage(cx, detail ? detail : message);
  if (!detail) {
    return ReportChromiumError(cx, type, "%", {text.get()});
  }
  {
    const ChromiumErrorContextCallback callback = cx->chromiumErrorContext;
    cx->chromiumErrorContext = nullptr;
    auto restore =
        mozilla::MakeScopeExit([&] { cx->chromiumErrorContext = callback; });
    ReportChromiumError(cx, type, "%", {text.get()});
  }
  if (!cx->isExceptionPending() || cx->isThrowingOutOfMemory()) {
    return false;
  }
  RootedValue exception(cx);
  if (cx->getPendingException(&exception) && exception.isObject() &&
      exception.toObject().is<ErrorObject>()) {
    exception.toObject().as<ErrorObject>().setMessageText(message);
  }
  return false;
}
