/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#ifndef vm_NativeBuiltinOrder_h
#define vm_NativeBuiltinOrder_h

#include "jspubtd.h"
#include "mozilla/Span.h"

namespace js {

// Native installation order for the Chromium-compatible realm policy. These
// lists describe member initialization order, not a fabricated property
// surface. Callers reuse only members present in the class's native spec
// tables, preserving their functions, accessors, flags, values, and symbols.
// New/experimental native members absent here are appended in their existing
// order. Missing members are never synthesized. Gecko realms retain the
// original class-spec order. |chromiumProfile| adds the classes that only a
// realm presenting itself as Chromium reorders.
inline mozilla::Span<const char* const> NativeBuiltinInitializationOrder(
    JSProtoKey key, bool prototype, bool chromiumProfile) {
  switch (key) {
    case JSProto_Object: {
      static constexpr const char* constructorOrder[] = {
          "length",
          "name",
          "prototype",
          "assign",
          "getOwnPropertyDescriptor",
          "getOwnPropertyDescriptors",
          "getOwnPropertyNames",
          "getOwnPropertySymbols",
          "hasOwn",
          "is",
          "preventExtensions",
          "seal",
          "create",
          "defineProperties",
          "defineProperty",
          "freeze",
          "getPrototypeOf",
          "setPrototypeOf",
          "isExtensible",
          "isFrozen",
          "isSealed",
          "keys",
          "entries",
          "fromEntries",
          "values",
          "groupBy",
      };
      static constexpr const char* prototypeOrder[] = {
          "constructor",      "__defineGetter__",
          "__defineSetter__", "hasOwnProperty",
          "__lookupGetter__", "__lookupSetter__",
          "isPrototypeOf",    "propertyIsEnumerable",
          "toString",         "valueOf",
          "__proto__",        "toLocaleString",
      };
      return prototype ? mozilla::Span<const char* const>(prototypeOrder)
                       : mozilla::Span<const char* const>(constructorOrder);
    }
    case JSProto_Function: {
      static constexpr const char* prototypeOrder[] = {
          "length", "name",     "constructor", "apply",  "bind",
          "call",   "toString", "arguments",   "caller",
      };
      return prototype ? mozilla::Span<const char* const>(prototypeOrder)
                       : mozilla::Span<const char* const>();
    }
    case JSProto_Array: {
      static constexpr const char* constructorOrder[] = {
          "length", "name", "prototype", "isArray", "from", "fromAsync", "of",
      };
      static constexpr const char* prototypeOrder[] = {
          "length",        "constructor", "at",
          "concat",        "copyWithin",  "fill",
          "find",          "findIndex",   "findLast",
          "findLastIndex", "lastIndexOf", "pop",
          "push",          "reverse",     "shift",
          "unshift",       "slice",       "sort",
          "splice",        "includes",    "indexOf",
          "join",          "keys",        "entries",
          "values",        "forEach",     "filter",
          "flat",          "flatMap",     "map",
          "every",         "some",        "reduce",
          "reduceRight",   "toReversed",  "toSorted",
          "toSpliced",     "with",        "toLocaleString",
          "toString",
      };
      return prototype ? mozilla::Span<const char* const>(prototypeOrder)
                       : mozilla::Span<const char* const>(constructorOrder);
    }
    case JSProto_String: {
      static constexpr const char* prototypeOrder[] = {
          "length",
          "constructor",
          "anchor",
          "at",
          "big",
          "blink",
          "bold",
          "charAt",
          "charCodeAt",
          "codePointAt",
          "concat",
          "endsWith",
          "fontcolor",
          "fontsize",
          "fixed",
          "includes",
          "indexOf",
          "isWellFormed",
          "italics",
          "lastIndexOf",
          "link",
          "localeCompare",
          "match",
          "matchAll",
          "normalize",
          "padEnd",
          "padStart",
          "repeat",
          "replace",
          "replaceAll",
          "search",
          "slice",
          "small",
          "split",
          "strike",
          "sub",
          "substr",
          "substring",
          "sup",
          "startsWith",
          "toString",
          "toWellFormed",
          "trim",
          "trimStart",
          "trimLeft",
          "trimEnd",
          "trimRight",
          "toLocaleLowerCase",
          "toLocaleUpperCase",
          "toLowerCase",
          "toUpperCase",
          "valueOf",
      };
      return prototype ? mozilla::Span<const char* const>(prototypeOrder)
                       : mozilla::Span<const char* const>();
    }
    case JSProto_Number: {
      static constexpr const char* constructorOrder[] = {
          "length",
          "name",
          "prototype",
          "isFinite",
          "isInteger",
          "isNaN",
          "isSafeInteger",
          "parseFloat",
          "parseInt",
          "MAX_VALUE",
          "MIN_VALUE",
          "NaN",
          "NEGATIVE_INFINITY",
          "POSITIVE_INFINITY",
          "MAX_SAFE_INTEGER",
          "MIN_SAFE_INTEGER",
          "EPSILON",
      };
      static constexpr const char* prototypeOrder[] = {
          "constructor", "toExponential", "toFixed",        "toPrecision",
          "toString",    "valueOf",       "toLocaleString",
      };
      return prototype ? mozilla::Span<const char* const>(prototypeOrder)
                       : mozilla::Span<const char* const>(constructorOrder);
    }
    case JSProto_Math: {
      static constexpr const char* constructorOrder[] = {
          "abs",   "acos",    "acosh", "asin",       "asinh",    "atan",
          "atanh", "atan2",   "ceil",  "cbrt",       "expm1",    "clz32",
          "cos",   "cosh",    "exp",   "floor",      "f16round", "fround",
          "hypot", "imul",    "log",   "log1p",      "log2",     "log10",
          "max",   "min",     "pow",   "random",     "round",    "sign",
          "sin",   "sinh",    "sqrt",  "sumPrecise", "tan",      "tanh",
          "trunc", "E",       "LN10",  "LN2",        "LOG10E",   "LOG2E",
          "PI",    "SQRT1_2", "SQRT2",
      };
      return prototype ? mozilla::Span<const char* const>()
                       : mozilla::Span<const char* const>(constructorOrder);
    }
    case JSProto_JSON: {
      static constexpr const char* constructorOrder[] = {
          "parse",
          "stringify",
          "rawJSON",
          "isRawJSON",
      };
      return prototype ? mozilla::Span<const char* const>()
                       : mozilla::Span<const char* const>(constructorOrder);
    }
    case JSProto_Date: {
      static constexpr const char* constructorOrder[] = {
          "length", "name", "prototype", "now", "parse", "UTC",
      };
      static constexpr const char* prototypeOrder[] = {
          "constructor",
          "toString",
          "toDateString",
          "toTimeString",
          "toISOString",
          "toUTCString",
          "toGMTString",
          "getDate",
          "setDate",
          "getDay",
          "getFullYear",
          "setFullYear",
          "getHours",
          "setHours",
          "getMilliseconds",
          "setMilliseconds",
          "getMinutes",
          "setMinutes",
          "getMonth",
          "setMonth",
          "getSeconds",
          "setSeconds",
          "getTime",
          "setTime",
          "getTimezoneOffset",
          "getUTCDate",
          "setUTCDate",
          "getUTCDay",
          "getUTCFullYear",
          "setUTCFullYear",
          "getUTCHours",
          "setUTCHours",
          "getUTCMilliseconds",
          "setUTCMilliseconds",
          "getUTCMinutes",
          "setUTCMinutes",
          "getUTCMonth",
          "setUTCMonth",
          "getUTCSeconds",
          "setUTCSeconds",
          "valueOf",
          "getYear",
          "setYear",
          "toJSON",
          "toLocaleString",
          "toLocaleDateString",
          "toLocaleTimeString",
          "toTemporalInstant",
      };
      return prototype ? mozilla::Span<const char* const>(prototypeOrder)
                       : mozilla::Span<const char* const>(constructorOrder);
    }
    case JSProto_Promise: {
      static constexpr const char* constructorOrder[] = {
          "length",     "name",          "prototype", "all",
          "allSettled", "any",           "race",      "resolve",
          "reject",     "withResolvers", "try",
      };
      return prototype ? mozilla::Span<const char* const>()
                       : mozilla::Span<const char* const>(constructorOrder);
    }
    case JSProto_Reflect: {
      static constexpr const char* constructorOrder[] = {
          "defineProperty",
          "deleteProperty",
          "apply",
          "construct",
          "get",
          "getOwnPropertyDescriptor",
          "getPrototypeOf",
          "has",
          "isExtensible",
          "ownKeys",
          "preventExtensions",
          "set",
          "setPrototypeOf",
      };
      return prototype ? mozilla::Span<const char* const>()
                       : mozilla::Span<const char* const>(constructorOrder);
    }
    case JSProto_RegExp: {
      static constexpr const char* prototypeOrder[] = {
          "constructor", "exec",        "dotAll",    "flags",    "global",
          "hasIndices",  "ignoreCase",  "multiline", "source",   "sticky",
          "unicode",     "unicodeSets", "compile",   "toString", "test",
      };
      return prototype ? mozilla::Span<const char* const>(prototypeOrder)
                       : mozilla::Span<const char* const>();
    }
    case JSProto_Symbol: {
      static constexpr const char* constructorOrder[] = {
          "length",      "name",          "prototype",   "for",
          "keyFor",      "asyncIterator", "hasInstance", "isConcatSpreadable",
          "iterator",    "match",         "matchAll",    "replace",
          "search",      "species",       "split",       "toPrimitive",
          "toStringTag", "unscopables",   "dispose",     "asyncDispose",
      };
      return prototype ? mozilla::Span<const char* const>()
                       : mozilla::Span<const char* const>(constructorOrder);
    }
    case JSProto_Map: {
      static constexpr const char* prototypeOrder[] = {
          "constructor",
          "get",
          "set",
          "has",
          "delete",
          "clear",
          "entries",
          "forEach",
          "keys",
          "size",
          "values",
          "getOrInsert",
          "getOrInsertComputed",
      };
      return prototype ? mozilla::Span<const char* const>(prototypeOrder)
                       : mozilla::Span<const char* const>();
    }
    case JSProto_Set: {
      static constexpr const char* prototypeOrder[] = {
          "constructor",  "has",
          "add",          "delete",
          "difference",   "clear",
          "entries",      "forEach",
          "intersection", "isSubsetOf",
          "isSupersetOf", "isDisjointFrom",
          "size",         "symmetricDifference",
          "union",        "values",
          "keys",
      };
      return prototype ? mozilla::Span<const char* const>(prototypeOrder)
                       : mozilla::Span<const char* const>();
    }
    case JSProto_Intl: {
      static constexpr const char* constructorOrder[] = {
          "getCanonicalLocales",
          "supportedValuesOf",
          "DateTimeFormat",
          "NumberFormat",
          "Collator",
          "v8BreakIterator",
          "PluralRules",
          "RelativeTimeFormat",
          "ListFormat",
          "Locale",
          "DisplayNames",
          "Segmenter",
          "DurationFormat",
      };
      return prototype ? mozilla::Span<const char* const>()
                       : mozilla::Span<const char* const>(constructorOrder);
    }
    case JSProto_DateTimeFormat: {
      static constexpr const char* prototypeOrder[] = {
          "constructor", "resolvedOptions", "formatToParts",
          "format",      "formatRange",     "formatRangeToParts",
      };
      return prototype ? mozilla::Span<const char* const>(prototypeOrder)
                       : mozilla::Span<const char* const>();
    }
    case JSProto_Error: {
      static constexpr const char* constructorOrder[] = {
          "length",    "name",
          "prototype", "captureStackTrace",
          "isError",   "stackTraceLimit",
      };
      return prototype ? mozilla::Span<const char* const>()
                       : mozilla::Span<const char* const>(constructorOrder);
    }
    case JSProto_ArrayBuffer: {
      static constexpr const char* prototypeOrder[] = {
          "constructor", "byteLength", "slice",    "maxByteLength",
          "resizable",   "resize",     "transfer", "transferToFixedLength",
          "detached",
      };
      return prototype ? mozilla::Span<const char* const>(prototypeOrder)
                       : mozilla::Span<const char* const>();
    }
    case JSProto_TypedArray: {
      static constexpr const char* prototypeOrder[] = {
          "constructor",
          "buffer",
          "byteLength",
          "byteOffset",
          "length",
          "entries",
          "keys",
          "values",
          "at",
          "copyWithin",
          "every",
          "fill",
          "filter",
          "find",
          "findIndex",
          "findLast",
          "findLastIndex",
          "forEach",
          "includes",
          "indexOf",
          "join",
          "lastIndexOf",
          "map",
          "reverse",
          "reduce",
          "reduceRight",
          "set",
          "slice",
          "some",
          "sort",
          "subarray",
          "toReversed",
          "toSorted",
          "with",
          "toLocaleString",
          "toString",
      };
      return prototype ? mozilla::Span<const char* const>(prototypeOrder)
                       : mozilla::Span<const char* const>();
    }
    case JSProto_BigInt: {
      static constexpr const char* constructorOrder[] = {
          "length", "name", "prototype", "asUintN", "asIntN",
      };
      return prototype ? mozilla::Span<const char* const>()
                       : mozilla::Span<const char* const>(constructorOrder);
    }
    case JSProto_Int8Array:
    case JSProto_Uint8Array:
    case JSProto_Int16Array:
    case JSProto_Uint16Array:
    case JSProto_Int32Array:
    case JSProto_Uint32Array:
    case JSProto_Float32Array:
    case JSProto_Float64Array:
    case JSProto_Uint8ClampedArray:
    case JSProto_BigInt64Array:
    case JSProto_BigUint64Array:
    case JSProto_Float16Array: {
      if (!chromiumProfile) {
        return {};
      }
      // The concrete typed arrays only add their element size (and, for
      // Uint8Array, the base64/hex helpers). Listing them makes the class
      // link its constructor and prototype before the permanent
      // BYTES_PER_ELEMENT constants are defined.
      static constexpr const char* constructorOrder[] = {
          "length",  "name", "prototype", "BYTES_PER_ELEMENT", "fromBase64",
          "fromHex",
      };
      static constexpr const char* prototypeOrder[] = {
          "constructor", "BYTES_PER_ELEMENT", "toBase64",
          "setFromBase64", "toHex",           "setFromHex",
      };
      return prototype ? mozilla::Span<const char* const>(prototypeOrder)
                       : mozilla::Span<const char* const>(constructorOrder);
    }
    default:
      return {};
  }
}

}  // namespace js

#endif  // vm_NativeBuiltinOrder_h
