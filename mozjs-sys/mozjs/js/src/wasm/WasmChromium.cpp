/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "wasm/WasmChromium.h"

#include "mozilla/EndianUtils.h"
#include "mozilla/Sprintf.h"
#include "mozilla/Utf8.h"

#include <algorithm>
#include <inttypes.h>
#include <string.h>

#include "js/CharacterEncoding.h"
#include "js/friend/ErrorMessages.h"
#include "js/Printf.h"
#include "vm/JSAtomUtils.h"
#include "vm/JSContext.h"
#include "vm/StringType.h"
#include "wasm/WasmCode.h"
#include "wasm/WasmCompileArgs.h"
#include "wasm/WasmConstants.h"
#include "wasm/WasmFrameIter.h"
#include "wasm/WasmInstance.h"
#include "wasm/WasmMetadata.h"

using namespace js;
using namespace js::wasm;

// ----------------------------------------------------------------------------
// The hash, which is V8's for strings: rapidhash with its default secret, and
// for more than |MaxHashedLength| characters the length.

static constexpr size_t MaxHashedLength = 16383;

static uint64_t Mix(uint64_t a, uint64_t b) {
  unsigned __int128 product = a;
  product *= b;
  return uint64_t(product) ^ uint64_t(product >> 64);
}

uint32_t wasm::ChromiumModuleHash(const BytecodeSource& source) {
  static constexpr uint64_t secret[] = {
      0x2d358dccaa6c78a5, 0x8bb84b93962eacc9, 0x4b33a62ed433d4a3};

  const size_t length = source.length();
  uint64_t hash = length;
  if (length <= MaxHashedLength) {
    uint8_t bytes[MaxHashedLength];
    source.copyTo(bytes);
    const uint8_t* p = bytes;
    auto read64 = [&p](size_t i) {
      return mozilla::LittleEndian::readUint64(p + i);
    };
    auto read32 = [&p](size_t i) {
      return uint64_t(mozilla::LittleEndian::readUint32(p + i));
    };

    uint64_t seed = Mix(secret[0], secret[1]) ^ length;
    uint64_t a = 0;
    uint64_t b = 0;
    if (length <= 16) {
      if (length >= 4) {
        const size_t last = length - 4;
        const size_t delta = (length & 24) >> (length >> 3);
        a = (read32(0) << 32) | read32(last);
        b = (read32(delta) << 32) | read32(last - delta);
      } else if (length) {
        a = (uint64_t(p[0]) << 56) | (uint64_t(p[length >> 1]) << 32) |
            p[length - 1];
      }
    } else {
      size_t remaining = length;
      if (remaining > 48) {
        uint64_t seed1 = seed;
        uint64_t seed2 = seed;
        do {
          seed = Mix(read64(0) ^ secret[0], read64(8) ^ seed);
          seed1 = Mix(read64(16) ^ secret[1], read64(24) ^ seed1);
          seed2 = Mix(read64(32) ^ secret[2], read64(40) ^ seed2);
          p += 48;
          remaining -= 48;
        } while (remaining >= 48);
        seed ^= seed1 ^ seed2;
      }
      if (remaining > 16) {
        seed = Mix(read64(0) ^ secret[2], read64(8) ^ seed ^ secret[1]);
        if (remaining > 32) {
          seed = Mix(read64(16) ^ secret[2], read64(24) ^ seed);
        }
      }
      // These can begin before |p|.
      p = bytes + length - 16;
      a = read64(0);
      b = read64(8);
    }
    a ^= secret[1];
    b ^= seed;
    unsigned __int128 product = a;
    product *= b;
    hash = Mix(uint64_t(product) ^ secret[0] ^ length,
               uint64_t(product >> 64) ^ secret[1]);
  }

  // V8 keeps 30 bits, which aren't zero, and the kind of the hash.
  constexpr uint32_t ZeroHash = 27;
  uint32_t bits = uint32_t(hash) & 0x3fffffff;
  return ((bits ? bits : ZeroHash) << 2) | 2;
}

// ----------------------------------------------------------------------------
// Names.

namespace {

// Reads numbers and names like V8's decoder.
class Reader {
  const uint8_t* begin_;
  const uint8_t* cur_;
  const uint8_t* end_;
  bool ok_ = true;

 public:
  Reader(const uint8_t* begin, const uint8_t* end)
      : begin_(begin), cur_(begin), end_(end) {}

  bool ok() const { return ok_; }
  bool more() const { return ok_ && cur_ < end_; }
  size_t offset() const { return cur_ - begin_; }
  size_t remaining() const { return end_ - cur_; }
  const uint8_t* current() const { return cur_; }

  uint8_t u8() {
    if (!more()) {
      ok_ = false;
      return 0;
    }
    return *cur_++;
  }

  // Where the number ended too early or was too long, if it did.
  template <typename T>
  T varU(size_t* failedAt = nullptr, bool* atEnd = nullptr) {
    constexpr unsigned maxBytes = (sizeof(T) * 8 + 6) / 7;
    T value = 0;
    for (unsigned i = 0; i < maxBytes; i++) {
      const bool isAtEnd = cur_ == end_;
      if (isAtEnd || (i + 1 == maxBytes && (*cur_ & 0x80))) {
        if (failedAt) {
          *failedAt = offset();
          *atEnd = isAtEnd;
        }
        ok_ = false;
        return 0;
      }
      const uint8_t byte = *cur_++;
      value |= T(byte & 0x7f) << (7 * i);
      if (!(byte & 0x80)) {
        break;
      }
    }
    return value;
  }

  mozilla::Span<const char> bytes(size_t length) {
    if (!ok_ || length > remaining()) {
      ok_ = false;
      return {};
    }
    auto result =
        mozilla::Span(reinterpret_cast<const char*>(cur_), length);
    cur_ += length;
    return result;
  }
};

struct RawNames {
  mozilla::Maybe<mozilla::Span<const char>> module;
  mozilla::Maybe<mozilla::Span<const char>> function;
};

}  // namespace

// V8 takes whatever it can from a name section, also of a wrong one.
static RawNames FindNames(const Code& code,
                          mozilla::Maybe<uint32_t> funcIndex) {
  RawNames result;
  const ShareableBytes* payload = code.codeTailMeta().nameSectionPayload;
  if (!payload) {
    return result;
  }
  constexpr uint8_t ModuleNames = 0;
  constexpr uint8_t FunctionNames = 1;
  Reader reader(payload->begin(), payload->end());
  bool hasFunctionNames = false;
  while (reader.more()) {
    const uint8_t type = reader.u8();
    const uint32_t length = reader.varU<uint32_t>();
    if ((type & 0x80) || !reader.ok() || length > reader.remaining()) {
      break;
    }
    if (type == ModuleNames) {
      auto name = reader.bytes(reader.varU<uint32_t>());
      if (reader.ok() && mozilla::IsUtf8(name)) {
        result.module = mozilla::Some(name);
      }
      if (!funcIndex) {
        break;
      }
    } else if (type == FunctionNames && funcIndex && !hasFunctionNames) {
      hasFunctionNames = true;
      const uint32_t count = reader.varU<uint32_t>();
      for (uint32_t i = 0; i < count && reader.ok(); i++) {
        const uint32_t index = reader.varU<uint32_t>();
        auto name = reader.bytes(reader.varU<uint32_t>());
        if (reader.ok() && index == *funcIndex && mozilla::IsUtf8(name)) {
          result.function = mozilla::Some(name);
        }
      }
    } else {
      (void)reader.bytes(length);
    }
  }
  return result;
}

static JSString* NewNameString(JSContext* cx, mozilla::Span<const char> name) {
  return JS_NewStringCopyUTF8N(cx, JS::UTF8Chars(name.data(), name.size()));
}

bool wasm::ChromiumNames(JSContext* cx, const Code& code, uint32_t funcIndex,
                         MutableHandleString moduleName,
                         MutableHandleString functionName) {
  RawNames names = FindNames(code, mozilla::Some(funcIndex));
  moduleName.set(nullptr);
  functionName.set(nullptr);
  if (names.module) {
    moduleName.set(NewNameString(cx, *names.module));
    if (!moduleName) {
      return false;
    }
  }
  if (names.function) {
    functionName.set(NewNameString(cx, *names.function));
    if (!functionName) {
      return false;
    }
  }
  return true;
}

JSAtom* wasm::ChromiumScriptName(JSContext* cx, const Code& code) {
  const CompileArgs& args = *code.codeMeta().compileArgs;
  if (args.scriptedCaller.kind != ScriptedCallerKind::IntroducedFilename) {
    const char* source = args.scriptedCaller.source.get();
    source = source ? source : "";
    return AtomizeUTF8Chars(cx, source, strlen(source));
  }
  Vector<char, 64> name(cx);
  constexpr char scheme[] = "wasm://wasm/";
  if (!name.append(scheme, sizeof(scheme) - 1)) {
    return nullptr;
  }
  RawNames names = FindNames(code, mozilla::Nothing());
  if (names.module && !names.module->IsEmpty() &&
      (!name.append(names.module->data(), names.module->size()) ||
       !name.append('-'))) {
    return nullptr;
  }
  char hash[16];
  SprintfLiteral(hash, "%08" PRIx32, args.chromiumHash);
  if (!name.append(hash, strlen(hash))) {
    return nullptr;
  }
  return AtomizeUTF8Chars(cx, name.begin(), name.length());
}

// ----------------------------------------------------------------------------
// Traps.

// The instruction that trapped, with the number after a prefix.
static uint32_t TrappingInstruction(JSContext* cx, uint32_t* secondary) {
  Activation* activation = cx->activation();
  if (!activation || !activation->isJit()) {
    return 0;
  }
  WasmFrameIter iter(activation->asJit());
  if (iter.done()) {
    return 0;
  }
  iter.enableInlinedFrames();
  const Code& code = iter.instance()->code();
  const ShareableBytes* section = code.codeTailMeta().codeSectionBytecode;
  const auto& range = code.codeMeta().codeSectionRange;
  const uint32_t offset = iter.lineOrBytecode();
  if (!section || !range || offset < range->start ||
      offset - range->start >= section->length()) {
    return 0;
  }
  Reader reader(section->begin() + (offset - range->start), section->end());
  const uint8_t op = reader.u8();
  if (op >= uint8_t(Op::GcPrefix) && op <= uint8_t(Op::ThreadPrefix)) {
    *secondary = reader.varU<uint32_t>();
  }
  return op;
}

const char* wasm::ChromiumTrapText(JSContext* cx, unsigned errorNumber) {
  uint32_t secondary = 0;
  const Op op = Op(TrappingInstruction(cx, &secondary));
  switch (errorNumber) {
    case JSMSG_WASM_UNREACHABLE:
      return "unreachable";
    case JSMSG_WASM_INTEGER_OVERFLOW:
      return op == Op::I32DivS || op == Op::I64DivS
                 ? "divide result unrepresentable"
                 : "float unrepresentable in integer range";
    case JSMSG_WASM_INVALID_CONVERSION:
      return "float unrepresentable in integer range";
    case JSMSG_WASM_INT_DIVIDE_BY_ZERO:
      return op == Op::I32RemS || op == Op::I32RemU || op == Op::I64RemS ||
                     op == Op::I64RemU
                 ? "remainder by zero"
                 : "divide by zero";
    case JSMSG_WASM_IND_CALL_TO_NULL:
      return "null function";
    case JSMSG_WASM_IND_CALL_BAD_SIG:
      return "function signature mismatch";
    case JSMSG_WASM_DEREF_NULL:
      return op == Op::ThrowRef ? "rethrowing null value"
                                : "dereferencing a null pointer";
    case JSMSG_WASM_BAD_CAST:
      return "illegal cast";
    case JSMSG_WASM_UNALIGNED_ACCESS:
      return "operation does not support unaligned accesses";
    case JSMSG_WASM_NONSHARED_WAIT:
      return "Atomics.wait cannot be called in this context";
    case JSMSG_WASM_ARRAY_IMP_LIMIT:
      return "requested new array is too large";
    case JSMSG_WASM_TABLE_OUT_OF_BOUNDS:
      return "table index is out of bounds";
    case JSMSG_WASM_OUT_OF_BOUNDS:
      if (op == Op::CallIndirect || op == Op::ReturnCallIndirect ||
          op == Op::TableGet || op == Op::TableSet ||
          (op == Op::MiscPrefix && secondary >= uint32_t(MiscOp::TableInit) &&
           secondary <= uint32_t(MiscOp::TableFill))) {
        return "table index is out of bounds";
      }
      return op == Op::GcPrefix ? "array element access out of bounds"
                                : "memory access out of bounds";
    default:
      return nullptr;
  }
}

// ----------------------------------------------------------------------------
// Decoding.

namespace {
struct Id {
  static constexpr uint8_t Custom = uint8_t(SectionId::Custom);
  static constexpr uint8_t Type = uint8_t(SectionId::Type);
  static constexpr uint8_t Table = uint8_t(SectionId::Table);
  static constexpr uint8_t Memory = uint8_t(SectionId::Memory);
  static constexpr uint8_t Global = uint8_t(SectionId::Global);
  static constexpr uint8_t Elem = uint8_t(SectionId::Elem);
  static constexpr uint8_t Code = uint8_t(SectionId::Code);
  static constexpr uint8_t DataCount = uint8_t(SectionId::DataCount);
  static constexpr uint8_t Tag = uint8_t(SectionId::Tag);
};
}  // namespace

static const char* SectionName(uint8_t section) {
  static constexpr const char* names[] = {
      "Unknown", "Type",   "Import", "Function", "Table",
      "Memory",  "Global", "Export", "Start",    "Element",
      "Code",    "Data",   "DataCount", "Tag"};
  return section <= Id::Tag ? names[section] : "<unknown>";
}

// The sizes of a memory or table, which begin at |reader|.
static UniqueChars LimitsError(Reader& reader, const uint8_t* module,
                               bool isMemory) {
  const char* name = isMemory ? "memory" : "table";
  const char* units = isMemory ? "pages" : "elements";
  auto offset = [&]() { return size_t(reader.current() - module); };

  const uint8_t flags = reader.u8();
  if (!reader.ok()) {
    return nullptr;
  }
  if (flags & ~0x7) {
    return JS_smprintf("invalid %s limits flags 0x%x @+%zu", name, flags,
                       offset() - 1);
  }
  const bool hasMaximum = flags & 1;
  const bool is64 = flags & 4;
  if ((flags & 2) && !(isMemory && hasMaximum)) {
    return JS_smprintf("%s @+%zu",
                       isMemory ? "shared memory must have a maximum defined"
                                : "invalid table limits flags",
                       offset() - 1);
  }
  // V8's limits for an initial and a maximum size.
  const uint64_t maxPages = is64 ? ChromiumMaxMemory64Pages : 65536;
  const uint64_t maxInitial = isMemory ? maxPages : MaxTableElemsRuntime;
  const uint64_t maxMaximum = isMemory ? maxPages
                              : is64   ? UINT64_MAX
                                       : UINT32_MAX;
  size_t start = offset();
  const uint64_t initial =
      is64 ? reader.varU<uint64_t>() : reader.varU<uint32_t>();
  if (!reader.ok()) {
    return nullptr;
  }
  if (initial > maxInitial) {
    return JS_smprintf("initial %s size (%" PRIu64
                       " %s) is larger than implementation limit (%" PRIu64
                       " %s) @+%zu",
                       name, initial, units, maxInitial, units, start);
  }
  if (!hasMaximum) {
    return nullptr;
  }
  start = offset();
  const uint64_t maximum =
      is64 ? reader.varU<uint64_t>() : reader.varU<uint32_t>();
  if (!reader.ok()) {
    return nullptr;
  }
  if (maximum > maxMaximum) {
    return JS_smprintf("maximum %s size (%" PRIu64
                       " %s) is larger than implementation limit (%" PRIu64
                       " %s) @+%zu",
                       name, maximum, units, maxMaximum, units, start);
  }
  if (maximum < initial) {
    return JS_smprintf("maximum %s size (%" PRIu64
                       " %s) is less than initial (%" PRIu64 " %s) @+%zu",
                       name, maximum, units, initial, units, start);
  }
  return nullptr;
}

UniqueChars wasm::ChromiumDecodeError(const BytecodeSource& source) {
  // The code can be in a region of its own. What comes after it isn't checked.
  const auto env = source.envSpan();
  const uint8_t* module = env.data();
  Reader reader(module, module + env.size());

  static constexpr uint8_t header[] = {0x00, 0x61, 0x73, 0x6d,
                                       0x01, 0x00, 0x00, 0x00};
  for (size_t offset : {size_t(0), size_t(4)}) {
    if (reader.remaining() < 4) {
      return JS_smprintf("expected 4 bytes, fell off end @+%zu", offset);
    }
    auto found = reader.bytes(4);
    const uint8_t* expected = header + offset;
    if (memcmp(expected, found.data(), 4) != 0) {
      auto byte = [&](size_t i) { return uint8_t(found[i]); };
      return JS_smprintf(
          "expected %s %02x %02x %02x %02x, found %02x %02x %02x %02x @+%zu",
          offset ? "version" : "magic word", expected[0], expected[1],
          expected[2], expected[3], byte(0), byte(1), byte(2), byte(3),
          offset);
    }
  }

  uint8_t nextSection = Id::Type;
  uint32_t seenSections = 0;
  while (reader.more()) {
    const size_t start = reader.offset();
    const uint8_t section = reader.u8();
    size_t failedAt = 0;
    bool atEnd = false;
    const uint32_t length = reader.varU<uint32_t>(&failedAt, &atEnd);
    if (!reader.ok()) {
      return JS_smprintf("%s while decoding section length @+%zu",
                         atEnd ? "reached end" : "length overflow", failedAt);
    }
    if (length > reader.remaining()) {
      if (source.hasCodeSection()) {
        // It is the code.
        return nullptr;
      }
      return JS_smprintf(
          "section (code %u, \"%s\") extends past end of the module (length "
          "%u, remaining bytes %zu) @+%zu",
          section, SectionName(section), length, reader.remaining(), start);
    }
    if (section > Id::Tag) {
      return JS_smprintf("unknown section code #0x%02x @+%zu", section,
                         reader.offset());
    }

    const size_t payload = reader.offset();
    if (section == Id::DataCount || section == Id::Tag) {
      if (seenSections & (1 << section)) {
        return JS_smprintf("Multiple %s sections not allowed @+%zu",
                           SectionName(section), payload);
      }
      seenSections |= 1 << section;
      const uint8_t before = section == Id::Tag ? Id::Memory : Id::Elem;
      const uint8_t after = section == Id::Tag ? Id::Global : Id::Code;
      if (nextSection > after) {
        return JS_smprintf(
            "The %s section must appear before the %s section @+%zu",
            SectionName(section), SectionName(after), payload);
      }
      nextSection = std::max<uint8_t>(nextSection, before + 1);
    } else if (section != Id::Custom) {
      if (section < nextSection) {
        return JS_smprintf("unexpected section <%s> @+%zu",
                           SectionName(section), payload);
      }
      nextSection = section + 1;
    }

    auto bytes = reader.bytes(length);
    if (section == Id::Memory || section == Id::Table) {
      const auto* begin = reinterpret_cast<const uint8_t*>(bytes.data());
      Reader contents(begin, begin + bytes.size());
      const uint32_t count = contents.varU<uint32_t>();
      for (uint32_t i = 0; i < count && contents.more(); i++) {
        if (section == Id::Table) {
          // Only the types that have one byte, without an initial value.
          const uint8_t type = contents.u8();
          if (type < 0x69 || type > 0x73) {
            break;
          }
        }
        if (UniqueChars text =
                LimitsError(contents, module, section == Id::Memory)) {
          return text;
        }
      }
    }
  }
  return nullptr;
}
