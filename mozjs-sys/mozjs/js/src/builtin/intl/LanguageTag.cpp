/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "builtin/intl/LanguageTag.h"

#include "mozilla/intl/Locale.h"
#include "mozilla/Span.h"
#include "mozilla/TextUtils.h"

#include "builtin/intl/CommonFunctions.h"
#include "builtin/intl/FormatBuffer.h"
#include "builtin/intl/StringAsciiChars.h"
#include "gc/Tracer.h"
#include "vm/JSAtomState.h"
#include "vm/JSContext.h"
#include "vm/Realm.h"

#include "vm/JSObject-inl.h"
#include "vm/ObjectOperations-inl.h"
#include "util/StringBuilder.h"
#include "util/Unicode.h"

// Chromium distinguishes malformed language/subtag spellings from a
// structurally plausible tag that ICU cannot accept. Keep this lexical check
// independent of the locale parser so grammar failures retain their cause.
static bool IsPlausibleLanguageTag(const JSLinearString* str) {
  size_t start = 0;
  for (size_t i = 0; i <= str->length(); i++) {
    if (i < str->length() && str->latin1OrTwoByteChar(i) != '-') {
      const char16_t ch = str->latin1OrTwoByteChar(i);
      if (start == 0 ? !mozilla::IsAsciiAlpha(ch)
                     : !mozilla::IsAsciiAlphanumeric(ch)) {
        return false;
      }
      continue;
    }
    const size_t length = i - start;
    if (start == 0) {
      if (!((length >= 2 && length <= 3) || (length >= 5 && length <= 8))) {
        return false;
      }
    } else if (length > 8 || (length == 0 && i != str->length())) {
      return false;
    }
    start = i + 1;
  }
  return true;
}

// V8's JSLocale::StartsWithUnicodeLanguageId: a tag that passes this loose
// check is lower-cased before ICU rejects it, and reported in that form.
static bool ChromiumStartsWithUnicodeLanguageId(const char* chars) {
  auto isAlpha = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
  };
  auto isDigit = [](char c) { return c >= '0' && c <= '9'; };
  auto all = [](const char* b, const char* e, auto pred) {
    for (; b < e; b++) {
      if (!pred(*b)) {
        return false;
      }
    }
    return true;
  };
  auto isAlnum = [&](char c) { return isAlpha(c) || isDigit(c); };

  // Split on '-' as std::getline does: a trailing empty token is dropped.
  const char* starts[64];
  const char* ends[64];
  size_t count = 0;
  const char* p = chars;
  while (*p) {
    const char* e = p;
    while (*e && *e != '-') {
      e++;
    }
    if (count == 64) {
      return false;
    }
    starts[count] = p;
    ends[count] = e;
    count++;
    p = *e ? e + 1 : e;
  }
  if (count == 0) {
    return false;
  }
  auto len = [&](size_t i) { return size_t(ends[i] - starts[i]); };
  auto isSingleton = [&](size_t i) {
    return len(i) == 1 && isAlnum(*starts[i]);
  };
  size_t l0 = len(0);
  if (!(((l0 >= 2 && l0 <= 3) || (l0 >= 5 && l0 <= 8)) &&
        all(starts[0], ends[0], isAlpha))) {
    return false;
  }
  if (count == 1) {
    return true;
  }
  if (isSingleton(1)) {
    return true;
  }
  size_t index = 1;
  if (len(index) == 4 && all(starts[index], ends[index], isAlpha)) {
    index++;
    if (index == count) {
      return true;
    }
  }
  if ((len(index) == 2 && all(starts[index], ends[index], isAlpha)) ||
      (len(index) == 3 && all(starts[index], ends[index], isDigit))) {
    index++;
  }
  for (; index < count; index++) {
    if (isSingleton(index)) {
      return true;
    }
    size_t n = len(index);
    bool variant =
        (n >= 5 && n <= 8 && all(starts[index], ends[index], isAlnum)) ||
        (n == 4 && isDigit(*starts[index]) &&
         all(starts[index], ends[index], isAlnum));
    if (!variant) {
      return false;
    }
  }
  return true;
}

void js::intl::ReportChromiumInvalidLanguageTag(JSContext* cx,
                                                Handle<JSLinearString*> str) {
  // ICU's text is not UTF-16: V8 gets every byte of what isn't UTF-8 as an
  // unknown character, and a null character as a space.
  Rooted<JSLinearString*> text(cx, str);
  JSStringBuilder readable(cx);
  bool isReadable = true;
  for (size_t i = 0; i < str->length(); i++) {
    const char16_t ch = str->latin1OrTwoByteChar(i);
    bool ok;
    if (unicode::IsLeadSurrogate(ch) && i + 1 < str->length() &&
        unicode::IsTrailSurrogate(str->latin1OrTwoByteChar(i + 1))) {
      ok = readable.append(ch) &&
           readable.append(str->latin1OrTwoByteChar(++i));
    } else if (!ch || unicode::IsSurrogate(ch)) {
      ok = ch ? readable.append(u"\uFFFD\uFFFD\uFFFD", 3)
              : readable.append(' ');
      isReadable = false;
    } else {
      ok = readable.append(ch);
    }
    if (!ok) {
      return;
    }
  }
  if (!isReadable) {
    text = readable.finishString();
    if (!text) {
      return;
    }
  }
  UniqueChars localeChars = StringToNewUTF8CharsZ(cx, *text);
  if (!localeChars) {
    return;
  }
  if (ChromiumStartsWithUnicodeLanguageId(localeChars.get())) {
    for (char* c = localeChars.get(); *c; c++) {
      if (*c >= 'A' && *c <= 'Z') {
        *c = char(*c - 'A' + 'a');
      }
    }
  }
  JS_ReportErrorNumberUTF8(cx, GetErrorMessage, nullptr,
                           JSMSG_CHROMIUM_INVALID_LANGUAGE_TAG,
                           localeChars.get());
}

bool js::intl::ParseLocale(JSContext* cx, Handle<JSLinearString*> str,
                               mozilla::intl::Locale& result,
                               bool forLocaleConstructor) {
  if (StringIsAscii(str)) {
    StringAsciiChars chars(str);
    if (!chars.init(cx)) {
      return false;
    }

    if (mozilla::intl::LocaleParser::TryParse(chars, result).isOk()) {
      return true;
    }
  }

  if (cx->realm()->creationOptions().compactNativeFunctionSource()) {
    // Measured against Chrome 158: every malformed tag is reported with its
    // spelling, except by the Intl.Locale constructor.
    const bool chromiumProfile =
        cx->realm()->creationOptions().chromiumProfile();
    if (forLocaleConstructor ||
        (!chromiumProfile && !IsPlausibleLanguageTag(str))) {
      JS_ReportErrorNumberASCII(cx, GetErrorMessage, nullptr,
                                JSMSG_CHROMIUM_INVALID_LOCALE);
      return false;
    }
    if (chromiumProfile) {
      ReportChromiumInvalidLanguageTag(cx, str);
      return false;
    }
    if (UniqueChars localeChars = StringToNewUTF8CharsZ(cx, *str)) {
      JS_ReportErrorNumberUTF8(cx, GetErrorMessage, nullptr,
                               JSMSG_CHROMIUM_INVALID_LANGUAGE_TAG,
                               localeChars.get());
    }
    return false;
  }

  if (UniqueChars localeChars = QuoteString(cx, str, '"')) {
    JS_ReportErrorNumberASCII(cx, GetErrorMessage, nullptr,
                              JSMSG_INVALID_LANGUAGE_TAG, localeChars.get());
  }
  return false;
}

bool js::intl::ParseStandaloneLanguageTag(
    Handle<JSLinearString*> str, mozilla::intl::LanguageSubtag& result) {
  // Tell the analysis the |IsStructurallyValidLanguageTag| function can't GC.
  JS::AutoSuppressGCAnalysis nogc;

  if (str->hasLatin1Chars()) {
    if (!mozilla::intl::IsStructurallyValidLanguageTag<Latin1Char>(
            str->latin1Range(nogc))) {
      return false;
    }
    result.Set<Latin1Char>(str->latin1Range(nogc));
  } else {
    if (!mozilla::intl::IsStructurallyValidLanguageTag<char16_t>(
            str->twoByteRange(nogc))) {
      return false;
    }
    result.Set<char16_t>(str->twoByteRange(nogc));
  }
  return true;
}

bool js::intl::ParseStandaloneScriptTag(Handle<JSLinearString*> str,
                                        mozilla::intl::ScriptSubtag& result) {
  // Tell the analysis the |IsStructurallyValidScriptTag| function can't GC.
  JS::AutoSuppressGCAnalysis nogc;

  if (str->hasLatin1Chars()) {
    if (!mozilla::intl::IsStructurallyValidScriptTag<Latin1Char>(
            str->latin1Range(nogc))) {
      return false;
    }
    result.Set<Latin1Char>(str->latin1Range(nogc));
  } else {
    if (!mozilla::intl::IsStructurallyValidScriptTag<char16_t>(
            str->twoByteRange(nogc))) {
      return false;
    }
    result.Set<char16_t>(str->twoByteRange(nogc));
  }
  return true;
}

bool js::intl::ParseStandaloneRegionTag(Handle<JSLinearString*> str,
                                        mozilla::intl::RegionSubtag& result) {
  // Tell the analysis the |IsStructurallyValidRegionTag| function can't GC.
  JS::AutoSuppressGCAnalysis nogc;

  if (str->hasLatin1Chars()) {
    if (!mozilla::intl::IsStructurallyValidRegionTag<Latin1Char>(
            str->latin1Range(nogc))) {
      return false;
    }
    result.Set<Latin1Char>(str->latin1Range(nogc));
  } else {
    if (!mozilla::intl::IsStructurallyValidRegionTag<char16_t>(
            str->twoByteRange(nogc))) {
      return false;
    }
    result.Set<char16_t>(str->twoByteRange(nogc));
  }
  return true;
}

template <typename CharT>
static bool ParseStandaloneVariantTag(
    mozilla::Span<const CharT> variantSubtags,
    mozilla::intl::Locale::VariantsVector& result, bool* success) {
  auto isValidVariantSubtag = [&](auto span) {
    // Tell the analysis the |IsStructurallyValidVariantTag| function can't GC.
    JS::AutoSuppressGCAnalysis nogc;
    return mozilla::intl::IsStructurallyValidVariantTag(span);
  };

  size_t start = 0;
  for (size_t index = 0; index < variantSubtags.size(); index++) {
    if (variantSubtags[index] == '-') {
      auto span = variantSubtags.FromTo(start, index);
      if (!isValidVariantSubtag(span)) {
        *success = false;
        return true;
      }

      if (!result.emplaceBack(span)) {
        return false;
      }

      start = index + 1;
    }
  }

  // Trailing variant subtag.
  auto span = variantSubtags.From(start);
  if (!isValidVariantSubtag(span)) {
    *success = false;
    return true;
  }

  if (!result.emplaceBack(span)) {
    return false;
  }

  *success = true;
  return true;
}

bool js::intl::ParseStandaloneVariantTag(
    Handle<JSLinearString*> str, mozilla::intl::Locale::VariantsVector& result,
    bool* success) {
  JS::AutoCheckCannotGC nogc;
  return str->hasLatin1Chars()
             ? ::ParseStandaloneVariantTag(
                   mozilla::Span{str->latin1Range(nogc)}, result, success)
             : ::ParseStandaloneVariantTag(
                   mozilla::Span{str->twoByteRange(nogc)}, result, success);
}

template <typename CharT>
static bool IsAsciiLowercaseAlpha(mozilla::Span<const CharT> span) {
  // Tell the analysis the |std::all_of| function can't GC.
  JS::AutoSuppressGCAnalysis nogc;

  const CharT* ptr = span.data();
  size_t length = span.size();
  return std::all_of(ptr, ptr + length, mozilla::IsAsciiLowercaseAlpha<CharT>);
}

static bool IsAsciiLowercaseAlpha(const JSLinearString* str) {
  JS::AutoCheckCannotGC nogc;
  if (str->hasLatin1Chars()) {
    return IsAsciiLowercaseAlpha<JS::Latin1Char>(str->latin1Range(nogc));
  }
  return IsAsciiLowercaseAlpha<char16_t>(str->twoByteRange(nogc));
}

template <typename CharT>
static bool IsAsciiAlpha(mozilla::Span<const CharT> span) {
  // Tell the analysis the |std::all_of| function can't GC.
  JS::AutoSuppressGCAnalysis nogc;

  const CharT* ptr = span.data();
  size_t length = span.size();
  return std::all_of(ptr, ptr + length, mozilla::IsAsciiAlpha<CharT>);
}

static bool IsAsciiAlpha(const JSLinearString* str) {
  JS::AutoCheckCannotGC nogc;
  if (str->hasLatin1Chars()) {
    return IsAsciiAlpha<JS::Latin1Char>(str->latin1Range(nogc));
  }
  return IsAsciiAlpha<char16_t>(str->twoByteRange(nogc));
}

JS::Result<JSLinearString*> js::intl::ParseStandaloneISO639LanguageTag(
    JSContext* cx, Handle<JSLinearString*> str) {
  // ISO-639 language codes contain either two or three characters.
  size_t length = str->length();
  if (length != 2 && length != 3) {
    return nullptr;
  }

  // We can directly the return the input below if it's in the correct case.
  bool isLowerCase = IsAsciiLowercaseAlpha(str);
  if (!isLowerCase) {
    // Must be an ASCII alpha string.
    if (!IsAsciiAlpha(str)) {
      return nullptr;
    }
  }

  mozilla::intl::LanguageSubtag languageTag;
  if (str->hasLatin1Chars()) {
    JS::AutoCheckCannotGC nogc;
    languageTag.Set<Latin1Char>(str->latin1Range(nogc));
  } else {
    JS::AutoCheckCannotGC nogc;
    languageTag.Set<char16_t>(str->twoByteRange(nogc));
  }

  if (!isLowerCase) {
    // The language subtag is canonicalized to lower case.
    languageTag.ToLowerCase();
  }

  // Reject the input if the canonical tag contains more than just a single
  // language subtag.
  if (mozilla::intl::Locale::ComplexLanguageMapping(languageTag)) {
    return nullptr;
  }

  // Take care to replace deprecated subtags with their preferred values.
  JSLinearString* result;
  if (mozilla::intl::Locale::LanguageMapping(languageTag) || !isLowerCase) {
    result = NewStringCopy<CanGC>(cx, languageTag.Span());
  } else {
    result = str;
  }
  if (!result) {
    return cx->alreadyReportedOOM();
  }
  return result;
}

JS::UniqueChars js::intl::FormatLocale(
    JSContext* cx, JS::Handle<JSLinearString*> locale,
    JS::HandleVector<UnicodeExtensionKeyword> keywords) {
  mozilla::intl::Locale tag;
  if (!ParseLocale(cx, locale, tag)) {
    return nullptr;
  }

  // |ApplyUnicodeExtensionToTag| applies the new keywords to the front of
  // the Unicode extension subtag. We're then relying on ICU to follow RFC
  // 6067, which states that any trailing keywords using the same key
  // should be ignored.
  if (!ApplyUnicodeExtensionToTag(cx, tag, keywords)) {
    return nullptr;
  }

  FormatBuffer<char> buffer(cx);
  if (auto result = tag.ToString(buffer); result.isErr()) {
    ReportInternalError(cx, result.unwrapErr());
    return nullptr;
  }
  return buffer.extractStringZ();
}

void js::intl::UnicodeExtensionKeyword::trace(JSTracer* trc) {
  TraceRoot(trc, &type_, "UnicodeExtensionKeyword::type");
}
