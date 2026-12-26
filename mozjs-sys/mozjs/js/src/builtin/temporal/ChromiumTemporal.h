/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * vim: set ts=8 sts=2 et sw=2 tw=80:
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef builtin_temporal_ChromiumTemporal_h
#define builtin_temporal_ChromiumTemporal_h

#include <stdint.h>

#include "js/ErrorReport.h"  // JSExnType
#include "js/TypeDecls.h"
#include "builtin/temporal/CalendarFields.h"
#include "builtin/temporal/TemporalTypes.h"

class JSLinearString;

namespace js::temporal {

// Errors of Temporal, worded for a realm that presents itself as Chromium
// (RealmCreationOptions::chromiumProfile). V8 implements Temporal with the Rust
// crates temporal_rs and ixdtf, and passes on their messages.

// Report `Temporal error: |text|`. Always returns false.
bool ReportChromiumTemporalError(JSContext* cx, JSExnType type,
                                 const char* text);

// What a string is parsed as.
enum class ChromiumTemporalGoal : uint8_t {
  DateTime,
  ZonedDateTime,
  RelativeTo,
  Instant,
  YearMonth,
  MonthDay,
  Time,
  Duration,
  UTCOffset,
  TimeZoneIdentifier,
};

// Check |string| like V8 does before the engine's parser reads it, and report
// the error V8's parser stops at. V8 also accepts a few strings that are not in
// the grammar: |string| is replaced by one with the same meaning that is.
bool CheckChromiumTemporalString(JSContext* cx, ChromiumTemporalGoal goal,
                                 JS::MutableHandle<JSLinearString*> string);

// The identifier of the calendar or time zone that |string| stands for, or null
// with an exception. The identifier may be one that doesn't exist.
JSLinearString* FindChromiumTemporalCalendar(
    JSContext* cx, JS::Handle<JSLinearString*> string);
JSLinearString* FindChromiumTemporalTimeZone(
    JSContext* cx, JS::Handle<JSLinearString*> string);

// Check that V8's integer types can hold the fields of a date that must not be
// constrained. V8 does this once it has read all fields and options.
bool CheckChromiumTemporalFieldRanges(JSContext* cx,
                                      JS::Handle<CalendarFields> fields);

// Check the days of an instant that isn't known to be valid. V8 does this where
// it applies an offset.
bool CheckChromiumTemporalDayRange(JSContext* cx,
                                   const EpochNanoseconds& epochNanoseconds);

// The class whose function runs, which is what most arguments are converted to.
enum class ChromiumTemporalClass : uint8_t {
  Other,
  Duration,
  Instant,
  PlainDate,
  PlainDateTime,
  PlainMonthDay,
  PlainTime,
  PlainYearMonth,
  ZonedDateTime,
};
ChromiumTemporalClass RunningChromiumTemporalClass(JSContext* cx);

// Whether the running function is Temporal's |name|, for example
// `PlainDate.from`.
bool IsRunningChromiumTemporalFunction(JSContext* cx, const char* name);

// Whether the running function is one of Temporal's constructors.
bool IsRunningChromiumTemporalConstructor(JSContext* cx);

// Replace the pending exception, unless script can't catch it, by one that says
// |text|. Always returns false.
bool ReplaceChromiumTemporalError(JSContext* cx, const char* text);

// The option |name| is |value|, which is not one of the strings it can be.
// Reports it for every realm. Always returns false.
bool ReportInvalidTemporalOption(JSContext* cx, const char* name,
                                 JSLinearString* value);

// The option |name| is missing. Always returns false.
bool ReportMissingChromiumTemporalOption(JSContext* cx, const char* name);

// RequireObjectArg for the arguments of Temporal's functions.
JSObject* RequireTemporalObjectArg(JSContext* cx, const char* name,
                                   const char* method, JS::HandleValue value);

}  // namespace js::temporal

#endif /* builtin_temporal_ChromiumTemporal_h */
