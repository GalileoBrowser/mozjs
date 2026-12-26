/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * vim: set ts=8 sts=2 et sw=2 tw=80:
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "builtin/temporal/ChromiumTemporal.h"

#include "mozilla/Span.h"
#include "mozilla/TextUtils.h"

#include <string.h>

#include "js/friend/ErrorMessages.h"  // js::GetErrorMessage, JSMSG_*
#include "js/Vector.h"
#include "util/Text.h"
#include "util/Unicode.h"
#include "vm/ChromiumErrors.h"
#include "vm/JSContext.h"
#include "vm/JSObject.h"
#include "vm/StringType.h"

#include "vm/JSObject-inl.h"
#include "builtin/temporal/Calendar.h"
#include "builtin/temporal/TemporalParser.h"
#include "builtin/temporal/TimeZone.h"

using namespace js;
using namespace js::temporal;

using mozilla::IsAsciiAlpha;
using mozilla::IsAsciiAlphanumeric;
using mozilla::IsAsciiDigit;
using mozilla::IsAsciiLowercaseAlpha;

bool js::temporal::ReportChromiumTemporalError(JSContext* cx, JSExnType type,
                                               const char* text) {
  return ReportChromiumError(cx, type, "Temporal error: %", {text});
}

// -----------------------------------------------------------------------------
// Strings.

namespace {

using Characters = mozilla::Span<const char16_t>;

// Finds the error that the crate ixdtf, and what temporal_rs adds to it, report
// for a string. The steps and their order are those of the crates. What a string
// means is left to the engine's parser.
class ErrorFinder {
 public:
  struct Record {
    bool hasDate = false;
    bool hasTime = false;
    bool hasZone = false;
    bool hasUTCDesignator = false;
    bool hasOffset = false;
    bool hasOffsetSeconds = false;
    size_t timeFractionDigits = 0;
    size_t timeFractionEnd = 0;
    size_t offsetFractionDigits = 0;
    Characters calendar;
    Characters zone;
    Characters offset;
  };

 private:
  // AnyTime is the crate's own function for a time, without what temporal_rs
  // checks.
  enum class Variant : uint8_t { DateTime, YearMonth, MonthDay, Time, AnyTime };

  static constexpr int End = -1;

  static constexpr char AbruptEnd[] = "Parsing ended abruptly.";
  static constexpr char InvalidEnd[] =
      "Unexpected character found after parsing was completed.";

  // The parts of a duration, in the order of their designators.
  static constexpr size_t DateUnits = 4;
  static constexpr size_t Units = DateUnits + 3;

  Characters source_;
  size_t position_ = 0;
  const char* error_ = nullptr;
  Record record_;
  Characters durationParts_[Units];
  bool repeatsDurationPart_ = false;

 public:
  static constexpr char TooManyDigits[] =
      "Fractional time exceeds nine digits.";

  explicit ErrorFinder(Characters source) : source_(source) {}

  // What find() read.
  const Record& record() const { return record_; }
  bool repeatsDurationPart() const { return repeatsDurationPart_; }

  // The last one of each part of a duration, which is the one that counts.
  [[nodiscard]] bool appendDuration(Vector<char16_t, 64>& result) const {
    if (!source_.empty() && isSign(source_[0]) && !result.append(source_[0])) {
      return false;
    }
    if (!result.append(u'P')) {
      return false;
    }
    bool hasTime = false;
    for (size_t i = 0; i < Units; i++) {
      if (durationParts_[i].empty()) {
        continue;
      }
      if (i >= DateUnits && !hasTime) {
        hasTime = true;
        if (!result.append(u'T')) {
          return false;
        }
      }
      if (!result.append(durationParts_[i].data(), durationParts_[i].size())) {
        return false;
      }
    }
    return true;
  }

  // Whether the string is in one of the formats that can stand for a calendar
  // or a time zone.
  bool findAnyFormat() {
    for (Variant variant : {Variant::DateTime, Variant::AnyTime,
                            Variant::YearMonth, Variant::MonthDay}) {
      record_ = Record();
      if (!recordError(variant, record_)) {
        return true;
      }
    }
    return false;
  }

  // V8 accepts names that the grammar doesn't: parts that begin like only other
  // characters do. No time zone has such a name.
  static bool isTimeZoneNameInGrammar(Characters name) {
    if (name.empty() || isSign(name[0])) {
      return true;
    }
    for (size_t i = 1; i < name.size(); i++) {
      if (name[i - 1] == '/' && !isZoneLeading(name[i])) {
        return false;
      }
    }
    return true;
  }

  bool isTimeZoneIdentifier() {
    restart();
    return timeZone() && close();
  }

  // The error, or null if the string is one of |goal|'s. Doesn't find that a
  // calendar or a time zone doesn't exist, nor too many digits after a time's
  // decimal separator, since that is checked later.
  const char* find(ChromiumTemporalGoal goal) {
    record_ = Record();
    switch (goal) {
      case ChromiumTemporalGoal::DateTime:
        return dateTimeError(record_);
      case ChromiumTemporalGoal::RelativeTo:
        // Tried with and without a time zone, and the last error counts.
        return dateTimeError(record_) ? zonedDateTimeError() : nullptr;
      case ChromiumTemporalGoal::ZonedDateTime:
        return zonedDateTimeError();
      case ChromiumTemporalGoal::Instant: {
        if (const char* error = recordError(Variant::DateTime, record_)) {
          return error;
        }
        if (!record_.hasTime ||
            !(record_.hasOffset || record_.hasUTCDesignator)) {
          return "Required fields missing from Instant string.";
        }
        return nullptr;
      }
      case ChromiumTemporalGoal::YearMonth:
        return shortFormError(Variant::YearMonth);
      case ChromiumTemporalGoal::MonthDay:
        return shortFormError(Variant::MonthDay);
      case ChromiumTemporalGoal::Time:
        if (const char* error = shortFormError(Variant::Time)) {
          return error;
        }
        if (!record_.hasTime) {
          return "PlainTime can only be parsed from strings with a time "
                 "component.";
        }
        return nullptr;
      case ChromiumTemporalGoal::Duration:
        restart();
        duration();
        return error_;
      case ChromiumTemporalGoal::UTCOffset:
        restart();
        if (utcOffset(record_) && close() &&
            record_.offsetFractionDigits > 9) {
          fail(TooManyDigits);
        }
        return error_;
      case ChromiumTemporalGoal::TimeZoneIdentifier:
        return isTimeZoneIdentifier() ? nullptr : "Invalid TimeZone Identifier";
    }
    MOZ_CRASH("invalid goal");
  }

 private:
  // Only the first error counts.
  bool fail(const char* error) {
    if (!error_) {
      error_ = error;
    }
    return false;
  }

  void restart() {
    position_ = 0;
    error_ = nullptr;
  }

  // The character |offset| further on.
  int peek(size_t offset = 0) const {
    return position_ + offset < source_.size() ? source_[position_ + offset]
                                               : End;
  }

  Characters sourceFrom(size_t start) const {
    return source_.FromTo(start, position_);
  }

  int next() {
    int ch = peek();
    position_++;
    return ch;
  }

  bool isNext(int ch) { return peek() == ch; }

  bool skipIf(bool condition) {
    position_ += condition;
    return condition;
  }

  bool close() {
    return position_ < source_.size() ? fail(InvalidEnd) : !error_;
  }

  static bool isDigit(int ch) { return ch != End && IsAsciiDigit(char16_t(ch)); }
  static bool isSign(int ch) { return ch == '+' || ch == '-'; }
  static bool isUTC(int ch) { return ch == 'Z' || ch == 'z'; }
  static bool isEither(int ch, char upper) {
    return ch == upper || ch == upper + ('a' - 'A');
  }
  static bool isZoneLeading(int ch) {
    return ch != End && (IsAsciiAlpha(char16_t(ch)) || ch == '_' || ch == '.');
  }
  static bool isZoneCharacter(int ch) {
    return isZoneLeading(ch) || isDigit(ch) || isSign(ch);
  }
  static bool isKeyLeading(int ch) {
    return ch != End && (IsAsciiLowercaseAlpha(char16_t(ch)) || ch == '_');
  }
  static bool isKeyCharacter(int ch) {
    return isKeyLeading(ch) || isDigit(ch) || ch == '-';
  }
  static bool isValueCharacter(int ch) {
    return ch != End && IsAsciiAlphanumeric(char16_t(ch));
  }

  bool digits(size_t count, const char* error, int* value) {
    *value = 0;
    for (size_t i = 0; i < count; i++) {
      int ch = next();
      if (error_) {
        return false;
      }
      if (ch == End) {
        return fail(AbruptEnd);
      }
      if (!isDigit(ch)) {
        return fail(error);
      }
      *value = *value * 10 + (ch - '0');
    }
    return true;
  }

  // ---------------------------------------------------------------------------
  // Dates.

  bool dateYear(int* year) {
    if (!isSign(peek())) {
      return digits(4, "Invalid character while parsing year value.", year);
    }
    static constexpr char Error[] =
        "Invalid character while parsing extended year value.";
    const bool isNegative = next() == '-';
    if (!digits(6, Error, year)) {
      return false;
    }
    if (isNegative && *year == 0) {
      return fail(Error);
    }
    *year = isNegative ? -*year : *year;
    return true;
  }

  bool dateMonth(int* month) {
    if (!digits(2, "Invalid character while parsing month value.", month)) {
      return false;
    }
    return (*month >= 1 && *month <= 12) ||
           fail("Parsed month value not in a valid range.");
  }

  bool dateDay(int* day) {
    return digits(2, "Invalid character while parsing day value.", day);
  }

  static int daysInMonth(int year, int month) {
    if (month == 2) {
      const bool isLeapYear =
          year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
      return isLeapYear ? 29 : 28;
    }
    return month == 4 || month == 6 || month == 9 || month == 11 ? 30 : 31;
  }

  bool date() {
    int year, month, day;
    if (!dateYear(&year)) {
      return false;
    }
    if (peek() == End) {
      return fail(AbruptEnd);
    }
    const bool hyphenated = skipIf(isNext('-'));
    if (!dateMonth(&month)) {
      return false;
    }
    if (isNext('-') != hyphenated) {
      return fail("Invalid character while parsing date separator.");
    }
    skipIf(hyphenated);
    if (!dateDay(&day)) {
      return false;
    }
    return (day >= 1 && day <= daysInMonth(year, month)) ||
           fail("Parsed day value not in a valid range.");
  }

  bool yearMonth() {
    int year, month;
    if (!dateYear(&year)) {
      return false;
    }
    skipIf(isNext('-'));
    return dateMonth(&month) && !error_;
  }

  bool monthDay() {
    if (peek() == End) {
      return fail(AbruptEnd);
    }
    if (skipIf(isNext('-'))) {
      if (peek() == End) {
        return fail(AbruptEnd);
      }
      if (!skipIf(isNext('-'))) {
        return fail("MonthDay must begin with a month or '--'");
      }
    }
    int month, day;
    if (!dateMonth(&month)) {
      return false;
    }
    skipIf(isNext('-'));
    if (!dateDay(&day)) {
      return false;
    }
    // Zero is found later.
    return day <= daysInMonth(4, month) || fail("MonthDay was not valid.");
  }

  // ---------------------------------------------------------------------------
  // Times.

  bool hour() {
    static constexpr char Error[] =
        "Invalid character while parsing hour value.";
    int value;
    return digits(2, Error, &value) && (value <= 23 || fail(Error));
  }

  bool minuteOrSecond(bool allowLeapSecond) {
    const char* error =
        allowLeapSecond
            ? "Invalid character while parsing second value in (0, 60] range."
            : "Invalid character while parsing minute/second value in (0, 59] "
              "range.";
    int value;
    return digits(2, error, &value) &&
           (value <= (allowLeapSecond ? 60 : 59) || fail(error));
  }

  bool fraction(size_t* count) {
    if (!isNext('.') && !isNext(',')) {
      return !error_;
    }
    next();
    while (isDigit(peek())) {
      position_++;
      ++*count;
    }
    return (!error_ && *count > 0) ||
           fail("Invalid character while parsing fraction part value.");
  }

  bool continuesTime() { return isNext(':') || isDigit(peek()); }

  bool time(Record& record) {
    if (!hour()) {
      return false;
    }
    if (!continuesTime()) {
      return !error_;
    }
    const bool separated = skipIf(isNext(':'));
    if (!minuteOrSecond(false)) {
      return false;
    }
    if (!continuesTime()) {
      return !error_;
    }
    if (isNext(':') != separated) {
      return fail("Invalid character while parsing time separator.");
    }
    skipIf(separated);
    return minuteOrSecond(true) && fraction(&record.timeFractionDigits) &&
           ((record.timeFractionEnd = position_), true);
  }

  // The sign, hour and minute of an offset.
  bool minutePrecisionOffset(bool* separated) {
    *separated = false;
    int sign = next();
    if (error_) {
      return false;
    }
    if (sign == End) {
      return fail(AbruptEnd);
    }
    if (!isSign(sign)) {
      return fail("UTC offset needs a sign");
    }
    if (!hour()) {
      return false;
    }
    if (!continuesTime()) {
      return !error_;
    }
    *separated = skipIf(isNext(':'));
    return minuteOrSecond(false);
  }

  bool utcOffset(Record& record) {
    const size_t start = position_;
    record.hasOffset = true;
    bool separated;
    if (!minutePrecisionOffset(&separated)) {
      return false;
    }
    record.offset = sourceFrom(start);
    if (!continuesTime()) {
      return !error_;
    }
    record.hasOffsetSeconds = true;
    if (isNext(':') != separated) {
      return fail("Invalid time zone character after '/'.");
    }
    skipIf(separated);
    return minuteOrSecond(false) && fraction(&record.offsetFractionDigits);
  }

  bool maybeZoneDesignator(Record& record) {
    if (isUTC(peek())) {
      position_++;
      record.hasUTCDesignator = true;
      return true;
    }
    return isSign(peek()) ? utcOffset(record) : !error_;
  }

  // ---------------------------------------------------------------------------
  // Annotations.

  bool timeZone() {
    if (peek() == End) {
      return fail(AbruptEnd);
    }
    if (isSign(peek())) {
      bool separated;
      if (!minutePrecisionOffset(&separated)) {
        return false;
      }
      return !continuesTime() ? !error_
                              : fail("Offset must be minute precision");
    }
    if (!isZoneLeading(peek())) {
      return fail("Invalid time zone leading character.");
    }
    position_++;
    while (peek() != End && !isNext(']')) {
      int ch = next();
      if (ch == '/') {
        if (!isZoneCharacter(peek())) {
          return fail("Expected time zone character after '/'.");
        }
        position_++;
      } else if (!isZoneCharacter(ch)) {
        return fail("Invalid IANA time zone character after '/'.");
      }
    }
    return !error_;
  }

  bool closeAnnotation() {
    return next() == ']' ? !error_ : fail("Invalid annotation close character.");
  }

  bool timeZoneAnnotation(Record& record) {
    next();
    skipIf(isNext('!'));
    const size_t start = position_;
    if (!timeZone()) {
      return false;
    }
    record.zone = sourceFrom(start);
    return closeAnnotation();
  }

  bool keyValueAnnotation(Variant variant, Record& record,
                          bool* criticalCalendar, bool* duplicateCalendar) {
    next();
    const bool isCritical = skipIf(isNext('!'));

    const size_t keyStart = position_;
    if (!isKeyLeading(peek())) {
      return fail("Invalid annotation key leading character.");
    }
    while (peek() != End && !isNext('=')) {
      if (!isKeyCharacter(next())) {
        return fail("Invalid annotation key character.");
      }
    }
    Characters key = sourceFrom(keyStart);
    if (next() != '=') {
      return fail("Invalid annotation key-value separator character.");
    }

    const size_t valueStart = position_;
    static constexpr char ValueError[] =
        "Invalid annotation value character.";
    if (!isValueCharacter(peek())) {
      return fail(ValueError);
    }
    while (peek() != End && !isNext(']')) {
      int ch = next();
      if (ch == '-') {
        if (!isValueCharacter(peek())) {
          return fail(
              "Expected annotation value character must exist after hyphen.");
        }
        position_++;
      } else if (!isValueCharacter(ch)) {
        return fail(ValueError);
      }
    }
    Characters value = sourceFrom(valueStart);
    if (!closeAnnotation()) {
      return false;
    }

    static constexpr char16_t CalendarKey[] = {'u', '-', 'c', 'a'};
    if (key != Characters(CalendarKey)) {
      return !isCritical ||
             fail("Unrecognized annoation is marked as critical.");
    }
    if (record.calendar.empty()) {
      record.calendar = value;
      *criticalCalendar = isCritical;
    } else if (*criticalCalendar || isCritical) {
      *duplicateCalendar |= record.calendar != value ||
                            variant != Variant::AnyTime;
    }
    return true;
  }

  // Whether the annotation is a time zone or `key=value`.
  bool isTimeZoneNext(bool* isTimeZone) {
    size_t offset = 1;
    if (peek(offset) == '!') {
      offset++;
    }
    if (peek(offset) == End) {
      return fail(AbruptEnd);
    }
    *isTimeZone = true;
    if (!isKeyLeading(peek(offset))) {
      return true;
    }
    for (offset++;; offset++) {
      switch (peek(offset)) {
        case End:
          return fail(AbruptEnd);
        case '=':
          *isTimeZone = false;
          return true;
        case ']':
          return true;
      }
    }
  }

  bool annotations(Variant variant, Record& record, bool* duplicateCalendar) {
    if (!isNext('[')) {
      return !error_;
    }
    if (!isTimeZoneNext(&record.hasZone) ||
        (record.hasZone && !timeZoneAnnotation(record))) {
      return false;
    }
    bool criticalCalendar = false;
    while (isNext('[')) {
      if (!keyValueAnnotation(variant, record, &criticalCalendar,
                              duplicateCalendar)) {
        return false;
      }
    }
    return !error_;
  }

  // ---------------------------------------------------------------------------
  // Goals.

  // A time that could be a date.
  bool checkTimeAmbiguity(size_t start) {
    const size_t end = position_;
    position_ = start;
    const bool isMonthDay = monthDay();
    error_ = nullptr;
    position_ = start;
    const bool isYearMonth = !isMonthDay && yearMonth();
    error_ = nullptr;
    position_ = end;
    return isMonthDay    ? fail("Time is ambiguous with MonthDay")
           : isYearMonth ? fail("Time is ambiguous with YearMonth")
                         : true;
  }

  bool parse(Variant variant, Record& record, bool* duplicateCalendar) {
    switch (variant) {
      case Variant::DateTime:
        if (!date()) {
          return false;
        }
        record.hasDate = true;
        if (isEither(peek(), 'T') || isNext(' ')) {
          position_++;
          record.hasTime = true;
          if (!time(record) ||
              !maybeZoneDesignator(record)) {
            return false;
          }
        }
        break;
      case Variant::YearMonth:
        if (!yearMonth()) {
          return false;
        }
        record.hasDate = true;
        break;
      case Variant::MonthDay:
        if (!monthDay()) {
          return false;
        }
        record.hasDate = true;
        break;
      case Variant::Time:
      case Variant::AnyTime: {
        const size_t start = position_;
        skipIf(isEither(peek(), 'T'));
        record.hasTime = true;
        if (!time(record) || !maybeZoneDesignator(record)) {
          return false;
        }
        if (!isNext('[') && !close()) {
          return false;
        }
        if (!checkTimeAmbiguity(start)) {
          return false;
        }
        break;
      }
    }
    return annotations(variant, record, duplicateCalendar) && close();
  }

  const char* recordError(Variant variant, Record& record) {
    restart();
    bool duplicateCalendar = false;
    if (!parse(variant, record, &duplicateCalendar)) {
      return error_;
    }
    if (record.offsetFractionDigits > 9 && variant != Variant::AnyTime) {
      return TooManyDigits;
    }
    if ((variant == Variant::MonthDay || variant == Variant::YearMonth) &&
        !record.calendar.empty() && !isISO8601(record.calendar)) {
      return "YearMonth/MonthDay formats only allowed for ISO calendar.";
    }
    if (duplicateCalendar) {
      return "Duplicate calendar value with critical flag found.";
    }
    if (variant == Variant::MonthDay) {
      // The only invalid date that is left: the day is zero.
      restart();
      int value;
      while (isNext('-')) {
        position_++;
      }
      if (digits(2, "", &value)) {
        skipIf(isNext('-'));
        if (digits(2, "", &value) && value == 0) {
          return "DateTime strings must contain a valid ISO date.";
        }
      }
      error_ = nullptr;
    }
    return nullptr;
  }

  static bool isISO8601(Characters calendar) {
    static constexpr char Name[] = "iso8601";
    if (calendar.size() != strlen(Name)) {
      return false;
    }
    for (size_t i = 0; i < calendar.size(); i++) {
      char16_t ch = calendar[i];
      if (mozilla::IsAsciiUppercaseAlpha(ch)) {
        ch += 'a' - 'A';
      }
      if (ch != char16_t(Name[i])) {
        return false;
      }
    }
    return true;
  }

  const char* dateTimeError(Record& record) {
    if (const char* error = recordError(Variant::DateTime, record)) {
      return error;
    }
    return record.hasUTCDesignator
               ? "UTC designator is not valid for DateTime parsing."
               : nullptr;
  }

  const char* zonedDateTimeError() {
    record_ = Record();
    if (const char* error = recordError(Variant::DateTime, record_)) {
      return error;
    }
    return record_.hasZone ? nullptr
                           : "Time zone annotation is required for parsing a "
                             "zoned date time.";
  }

  // Strings that can also be a date and time.
  const char* shortFormError(Variant variant) {
    if (const char* error = recordError(variant, record_)) {
      record_ = Record();
      if (dateTimeError(record_)) {
        return error;
      }
    }
    return record_.hasUTCDesignator
               ? "UTC designator is not valid for plain date/time parsing."
               : nullptr;
  }

  // ---------------------------------------------------------------------------
  // Durations.

  bool durationValue(uint64_t* value) {
    *value = 0;
    while (isDigit(peek())) {
      const uint64_t digit = uint64_t(next() - '0');
      if (*value > (UINT64_MAX - digit) / 10) {
        return fail("Provided Duration field value exceeds supported range.");
      }
      *value = *value * 10 + digit;
    }
    return !error_;
  }

  // The rank of a designator in |units|, from 1.
  static size_t rankOf(const char* units, int ch) {
    for (size_t i = 0; units[i]; i++) {
      if (isEither(ch, units[i])) {
        return i + 1;
      }
    }
    return 0;
  }

  void setDurationPart(size_t index, size_t start) {
    repeatsDurationPart_ |= !durationParts_[index].empty();
    durationParts_[index] = sourceFrom(start);
  }

  bool duration() {
    if (peek() == End) {
      return fail(AbruptEnd);
    }
    skipIf(isSign(peek()));
    int designator = next();
    if (designator == End) {
      return fail(AbruptEnd);
    }
    if (!isEither(designator, 'P')) {
      return fail("Invalid duration designator.");
    }
    if (peek() == End) {
      return fail(AbruptEnd);
    }

    size_t previous = 0;
    while (isDigit(peek())) {
      const size_t start = position_;
      uint64_t value;
      if (!durationValue(&value)) {
        return false;
      }
      const size_t rank = rankOf("YMWD", next());
      if (!rank) {
        return fail(AbruptEnd);
      }
      if (rank < previous) {
        return fail("Invalid date duration part order.");
      }
      if (rank < DateUnits && value > UINT32_MAX) {
        return fail("Provided Duration field value exceeds supported range.");
      }
      previous = rank;
      setDurationPart(rank - 1, start);
    }

    size_t fractionDigits = 0;
    if (skipIf(isEither(peek(), 'T'))) {
      if (!isDigit(peek())) {
        return fail("Invalid time duration designator.");
      }
      previous = 0;
      while (isDigit(peek())) {
        const size_t start = position_;
        uint64_t value;
        if (!durationValue(&value) || !fraction(&fractionDigits)) {
          return false;
        }
        const size_t rank = rankOf("HMS", next());
        if (!rank) {
          return fail(AbruptEnd);
        }
        if (rank < previous) {
          return fail("Invalid time duration part order.");
        }
        previous = rank;
        setDurationPart(DateUnits + rank - 1, start);
        if (fractionDigits) {
          if (isDigit(peek())) {
            return fail(InvalidEnd);
          }
          break;
        }
      }
    }
    return close() && (fractionDigits <= 9 || fail(TooManyDigits));
  }
};

}  // namespace

static bool CopySource(JSContext* cx, JSLinearString* string,
                       Vector<char16_t, 64>& source) {
  if (!source.resize(string->length())) {
    return false;
  }
  CopyChars(source.begin(), *string);
  return true;
}

static Characters ToSpan(const Vector<char16_t, 64>& source) {
  return Characters(source.begin(), source.length());
}

static JSLinearString* ToString(JSContext* cx, Characters characters) {
  return NewStringCopyN<CanGC>(cx, characters.data(), characters.size());
}

// Strings are converted to UTF-8 for the crates, except that Latin-1 characters
// are passed as they are. Not all functions use what isn't UTF-8.
static bool IsConvertible(Characters source, bool isLatin1Invalid) {
  bool hasOnlyLatin1 = true;
  bool hasOnlyASCII = true;
  for (size_t i = 0; i < source.size(); i++) {
    const char16_t ch = source[i];
    if (unicode::IsSurrogate(ch)) {
      if (!unicode::IsLeadSurrogate(ch) || i + 1 == source.size() ||
          !unicode::IsTrailSurrogate(source[i + 1])) {
        return false;
      }
      i++;
    }
    hasOnlyLatin1 &= ch <= JSString::MAX_LATIN1_CHAR;
    hasOnlyASCII &= mozilla::IsAscii(ch);
  }
  return !isLatin1Invalid || !hasOnlyLatin1 || hasOnlyASCII;
}

bool js::temporal::CheckChromiumTemporalString(
    JSContext* cx, ChromiumTemporalGoal goal,
    MutableHandle<JSLinearString*> string) {
  MOZ_ASSERT(UsesChromiumErrors(cx));

  Vector<char16_t, 64> source(cx);
  if (!CopySource(cx, string, source)) {
    return false;
  }
  if (goal != ChromiumTemporalGoal::UTCOffset &&
      !IsConvertible(ToSpan(source),
                     goal == ChromiumTemporalGoal::RelativeTo)) {
    return ReportChromiumTemporalError(cx, JSEXN_RANGEERR, "");
  }

  ErrorFinder finder(ToSpan(source));
  if (const char* error = finder.find(goal)) {
    return ReportChromiumTemporalError(cx, JSEXN_RANGEERR, error);
  }

  Vector<char16_t, 64> replacement(cx);
  const auto& record = finder.record();
  if (!ErrorFinder::isTimeZoneNameInGrammar(
          goal == ChromiumTemporalGoal::TimeZoneIdentifier ? ToSpan(source)
                                                           : record.zone)) {
    if (goal == ChromiumTemporalGoal::TimeZoneIdentifier ||
        goal == ChromiumTemporalGoal::ZonedDateTime ||
        goal == ChromiumTemporalGoal::RelativeTo) {
      return ReportChromiumTemporalError(cx, JSEXN_RANGEERR,
                                         "Unknown time zone identifier");
    }
    // The name isn't used. Leave out the annotation.
    size_t start = record.zone.data() - source.begin();
    const size_t end = start + record.zone.size() + 1;
    start -= source[start - 1] == '!' ? 2 : 1;
    if (!replacement.append(source.begin(), start) ||
        !replacement.append(source.begin() + end, source.length() - end)) {
      return false;
    }
  } else if (finder.repeatsDurationPart()) {
    if (!finder.appendDuration(replacement)) {
      return false;
    }
  } else if (record.timeFractionDigits > 9) {
    // V8 finds this after it looked for the time zone and the calendar.
    if (goal == ChromiumTemporalGoal::ZonedDateTime ||
        (goal == ChromiumTemporalGoal::RelativeTo && record.hasZone)) {
      Rooted<JSString*> identifier(cx, ToString(cx, record.zone));
      Rooted<ParsedTimeZone> parsed(cx);
      Rooted<TimeZoneValue> timeZone(cx);
      if (!identifier || !ParseTimeZoneIdentifier(cx, identifier, &parsed) ||
          !ToTemporalTimeZone(cx, parsed, &timeZone)) {
        return false;
      }
    }
    if (goal != ChromiumTemporalGoal::Time &&
        goal != ChromiumTemporalGoal::Instant && !record.calendar.empty()) {
      Rooted<JSString*> identifier(cx, ToString(cx, record.calendar));
      Rooted<CalendarValue> calendar(cx);
      if (!identifier || !CanonicalizeCalendar(cx, identifier, &calendar)) {
        return false;
      }
    }
    if (goal != ChromiumTemporalGoal::RelativeTo || record.hasZone) {
      return ReportChromiumTemporalError(cx, JSEXN_RANGEERR,
                                         ErrorFinder::TooManyDigits);
    }

    // Only the date is used.
    const size_t end = record.timeFractionEnd;
    if (!replacement.append(source.begin(),
                            end - (record.timeFractionDigits - 9)) ||
        !replacement.append(source.begin() + end, source.length() - end)) {
      return false;
    }
  } else {
    return true;
  }

  JSLinearString* result = ToString(cx, ToSpan(replacement));
  if (!result) {
    return false;
  }
  string.set(result);
  return true;
}

bool js::temporal::CheckChromiumTemporalFieldRanges(
    JSContext* cx, Handle<CalendarFields> fields) {
  MOZ_ASSERT(UsesChromiumErrors(cx));

  auto isInRange = [&](CalendarField field, double value, double min,
                       double max) {
    return !fields.has(field) || (value >= min && value <= max);
  };
  if (isInRange(CalendarField::Year, fields.year(), INT32_MIN, INT32_MAX) &&
      isInRange(CalendarField::Month, fields.month(), 0, UINT8_MAX) &&
      isInRange(CalendarField::Day, fields.day(), 0, UINT8_MAX) &&
      isInRange(CalendarField::EraYear, fields.eraYear(), INT32_MIN,
                INT32_MAX)) {
    return true;
  }
  return ReportChromiumTemporalError(cx, JSEXN_RANGEERR,
                                     "Integer out of range.");
}

bool js::temporal::CheckChromiumTemporalDayRange(
    JSContext* cx, const EpochNanoseconds& epochNanoseconds) {
  // The limits of an instant are whole days, and all of the last one is valid.
  constexpr auto oneDay = EpochDuration::fromDays(1);
  if (epochNanoseconds >= EpochNanoseconds::min() &&
      epochNanoseconds < EpochNanoseconds::max() + oneDay) {
    return true;
  }
  return ReportChromiumTemporalError(cx, JSEXN_RANGEERR,
                                     "Not in a valid ISO day range.");
}

JSLinearString* js::temporal::FindChromiumTemporalCalendar(
    JSContext* cx, Handle<JSLinearString*> string) {
  MOZ_ASSERT(UsesChromiumErrors(cx));

  Vector<char16_t, 64> source(cx);
  if (!CopySource(cx, string, source)) {
    return nullptr;
  }
  ErrorFinder finder(ToSpan(source));
  if (!finder.findAnyFormat()) {
    return string;
  }
  Characters calendar = finder.record().calendar;
  return calendar.empty() ? NewStringCopyZ<CanGC>(cx, "iso8601")
                          : ToString(cx, calendar);
}

JSLinearString* js::temporal::FindChromiumTemporalTimeZone(
    JSContext* cx, Handle<JSLinearString*> string) {
  MOZ_ASSERT(UsesChromiumErrors(cx));

  Vector<char16_t, 64> source(cx);
  if (!CopySource(cx, string, source)) {
    return nullptr;
  }
  if (!IsConvertible(ToSpan(source), false)) {
    ReportChromiumTemporalError(cx, JSEXN_RANGEERR, "");
    return nullptr;
  }

  // What looks like a name can still be another format.
  ErrorFinder finder(ToSpan(source));
  if (finder.isTimeZoneIdentifier()) {
    Rooted<ParsedTimeZone> parsed(cx);
    Rooted<TimeZoneValue> timeZone(cx);
    if (ParseTimeZoneIdentifier(cx, string, &parsed) &&
        ToTemporalTimeZone(cx, parsed, &timeZone)) {
      return string;
    }
    if (!cx->isExceptionPending() || cx->isThrowingOutOfMemory()) {
      return nullptr;
    }
    cx->clearPendingException();
  }

  if (finder.findAnyFormat()) {
    const auto& record = finder.record();
    if (record.hasZone && ErrorFinder::isTimeZoneNameInGrammar(record.zone)) {
      return ToString(cx, record.zone);
    }
    if (record.hasUTCDesignator && !record.hasZone) {
      return NewStringCopyZ<CanGC>(cx, "UTC");
    }
    if (record.hasOffset && !record.hasOffsetSeconds && !record.hasZone) {
      return ToString(cx, record.offset);
    }
  }
  ReportChromiumTemporalError(cx, JSEXN_RANGEERR,
                              "Not a valid time zone string");
  return nullptr;
}

// -----------------------------------------------------------------------------
// Functions.

ChromiumTemporalClass js::temporal::RunningChromiumTemporalClass(
    JSContext* cx) {
  UniqueChars name = ChromiumRunningBuiltinName(cx);
  if (!name) {
    cx->clearPendingException();
    return ChromiumTemporalClass::Other;
  }
  static constexpr struct {
    const char* prefix;
    ChromiumTemporalClass value;
  } classes[] = {
      {"Temporal.Duration.", ChromiumTemporalClass::Duration},
      {"Temporal.Instant.", ChromiumTemporalClass::Instant},
      {"Temporal.PlainDate.", ChromiumTemporalClass::PlainDate},
      {"Temporal.PlainDateTime.", ChromiumTemporalClass::PlainDateTime},
      {"Temporal.PlainMonthDay.", ChromiumTemporalClass::PlainMonthDay},
      {"Temporal.PlainTime.", ChromiumTemporalClass::PlainTime},
      {"Temporal.PlainYearMonth.", ChromiumTemporalClass::PlainYearMonth},
      {"Temporal.ZonedDateTime.", ChromiumTemporalClass::ZonedDateTime},
  };
  for (const auto& entry : classes) {
    if (strncmp(name.get(), entry.prefix, strlen(entry.prefix)) == 0) {
      return entry.value;
    }
  }
  return ChromiumTemporalClass::Other;
}

bool js::temporal::IsRunningChromiumTemporalFunction(JSContext* cx,
                                                     const char* name) {
  UniqueChars running = ChromiumRunningBuiltinName(cx);
  if (!running) {
    cx->clearPendingException();
    return false;
  }
  static constexpr char Prefix[] = "Temporal.";
  return strncmp(running.get(), Prefix, strlen(Prefix)) == 0 &&
         strcmp(running.get() + strlen(Prefix), name) == 0;
}

bool js::temporal::IsRunningChromiumTemporalConstructor(JSContext* cx) {
  // A constructor is found as the property of the namespace object.
  UniqueChars running = ChromiumRunningBuiltinName(cx);
  if (!running) {
    cx->clearPendingException();
    return false;
  }
  static constexpr char Prefix[] = "Temporal.";
  return strncmp(running.get(), Prefix, strlen(Prefix)) == 0 &&
         !strchr(running.get() + strlen(Prefix), '.');
}

bool js::temporal::ReplaceChromiumTemporalError(JSContext* cx,
                                                const char* text) {
  if (!cx->isExceptionPending() || cx->isThrowingOutOfMemory()) {
    return false;
  }
  cx->clearPendingException();
  return ReportChromiumTemporalError(cx, JSEXN_RANGEERR, text);
}

bool js::temporal::ReportInvalidTemporalOption(JSContext* cx, const char* name,
                                               JSLinearString* value) {
  if (UsesChromiumErrors(cx)) {
    UniqueChars function = ChromiumRunningBuiltinName(cx);
    if (!function) {
      return false;
    }
    // Some functions have another function's name in V8.
    static constexpr struct {
      const char* function;
      const char* name;
    } otherNames[] = {
        {"Temporal.PlainTime.prototype.round",
         "Temporal.PlainDateTime.prototype.round"},
        {"Temporal.ZonedDateTime.prototype.round",
         "Temporal.PlainDateTime.prototype.round"},
        {"Temporal.ZonedDateTime.prototype.until",
         "Temporal.ZonedDateTime.prototype.since"},
        {"Temporal.PlainDateTime.prototype.toString",
         "Temporal.DateTime.prototype.toString"},
        {"Temporal.PlainMonthDay.prototype.with",
         "Temporal.PlainYearMonth.prototype.with"},
    };
    const char* functionName = function.get();
    for (const auto& other : otherNames) {
      if (strcmp(functionName, other.function) == 0) {
        functionName = other.name;
        break;
      }
    }
    UniqueChars text = EncodeChromiumMessage(cx, value);
    return ReportChromiumError(
        cx, JSEXN_RANGEERR, "Value % out of range for % options property %",
        {text.get(), functionName, name});
  }
  if (auto chars = QuoteString(cx, value, '"')) {
    JS_ReportErrorNumberUTF8(cx, GetErrorMessage, nullptr,
                             JSMSG_INVALID_OPTION_VALUE, name, chars.get());
  }
  return false;
}

bool js::temporal::ReportMissingChromiumTemporalOption(JSContext* cx,
                                                       const char* name) {
  return ReportInvalidTemporalOption(cx, name, cx->names().undefined);
}

JSObject* js::temporal::RequireTemporalObjectArg(JSContext* cx,
                                                 const char* name,
                                                 const char* method,
                                                 HandleValue value) {
  if (value.isObject() || !UsesChromiumErrors(cx)) {
    return RequireObjectArg(cx, name, method, value);
  }

  auto isMethod = [&](std::initializer_list<const char*> names) {
    for (const char* other : names) {
      if (strcmp(method, other) == 0) {
        return true;
      }
    }
    return false;
  };

  const ChromiumTemporalClass running = RunningChromiumTemporalClass(cx);
  const char* text;
  if (strcmp(name, "options") == 0) {
    if (isMethod({"compare"})) {
      text = "Option must be object: relativeTo.";
    } else if (isMethod({"toZonedDateTime"}) ||
               (running == ChromiumTemporalClass::ZonedDateTime &&
                isMethod({"from", "with"}))) {
      text = "Option must be object: disambiguation.";
    } else if (isMethod({"from", "with", "add", "subtract"})) {
      text = "Option must be object: overflow.";
    } else {
      ReportChromiumError(cx, JSEXN_TYPEERR, "invalid_argument");
      return nullptr;
    }
  } else if (strcmp(name, "roundTo") == 0) {
    if (value.isUndefined()) {
      text = "Must specify a roundTo parameter.";
    } else if (running == ChromiumTemporalClass::Instant) {
      ReportChromiumError(cx, JSEXN_TYPEERR, "invalid_argument");
      return nullptr;
    } else {
      text = "roundTo must be an object.";
    }
  } else if (strcmp(name, "totalOf") == 0) {
    text = value.isUndefined() ? "Must specify a totalOf parameter"
                               : "totalOf must be an object.";
  } else if (strcmp(name, "temporalDurationLike") == 0) {
    text = "Must provide a duration.";
  } else if (isMethod({"toPlainDate"})) {
    text = "year argument must be an object.";
  } else if (isMethod({"with"})) {
    text = "Argument to with() must contain some date/time fields.";
  } else {
    text = value.isUndefined() ? "Must specify a direction parameter."
                               : "directionParam must be object or string.";
  }
  ReportChromiumTemporalError(cx, JSEXN_TYPEERR, text);
  return nullptr;
}
