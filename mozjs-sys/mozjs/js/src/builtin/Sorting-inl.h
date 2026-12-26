/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef builtin_Sorting_inl_h
#define builtin_Sorting_inl_h

#include "builtin/Sorting.h"

#include <algorithm>
#include <bit>
#include <iterator>

#include "js/Conversions.h"
#include "vm/JSContext.h"
#include "vm/JSFunction.h"
#include "vm/JSObject.h"
#include "vm/Realm.h"

namespace js {

void ArraySortData::init(JSObject* obj, JSObject* comparator, ValueVector&& vec,
                         uint32_t length, uint32_t denseLen) {
  MOZ_ASSERT(!vec.empty(), "must have items to sort");
  MOZ_ASSERT(denseLen <= length);

  obj_ = obj;
  comparator_ = comparator;

  this->length = length;
  this->denseLen = denseLen;
  this->vec = std::move(vec);

  auto getComparatorKind = [](JSContext* cx, JSObject* comparator) {
    if (!comparator->is<JSFunction>()) {
      return ComparatorKind::Unoptimized;
    }
    JSFunction* fun = &comparator->as<JSFunction>();
    if (!fun->hasJitEntry() || fun->isClassConstructor() ||
        fun->isTrampolineNative()) {
      return ComparatorKind::Unoptimized;
    }
    if (fun->realm() == cx->realm() && fun->nargs() <= ComparatorActualArgs) {
      return ComparatorKind::JSSameRealmNoUnderflow;
    }
    return ComparatorKind::JS;
  };
  comparatorKind_ = getComparatorKind(cx(), comparator);
}

ArraySortData::ArraySortData(JSContext* cx) : cx_(cx) {
#ifdef DEBUG
  cx_->liveArraySortDataInstances++;
#endif
}

void ArraySortData::freeMallocData() {
  vec.clearAndFree();
#ifdef DEBUG
  MOZ_ASSERT(cx_->liveArraySortDataInstances > 0);
  cx_->liveArraySortDataInstances--;
#endif
}

template <ArraySortKind Kind>
static MOZ_ALWAYS_INLINE ArraySortResult
MaybeYieldToComparator(ArraySortData* d, const Value& x, const Value& y) {
  if constexpr (Kind == ArraySortKind::Array) {
    // https://tc39.es/ecma262/#sec-comparearrayelements
    // 23.1.3.30.2 CompareArrayElements ( x, y, comparefn )

    // Steps 1-2.
    if (x.isUndefined()) {
      d->setComparatorReturnValue(Int32Value(y.isUndefined() ? 0 : 1));
      return ArraySortResult::Done;
    }

    // Step 3.
    if (y.isUndefined()) {
      d->setComparatorReturnValue(Int32Value(-1));
      return ArraySortResult::Done;
    }
  } else {
    // https://tc39.es/ecma262/#sec-comparetypedarrayelements
    // 23.2.4.7 CompareTypedArrayElements ( x, y, comparefn )

    // Step 1.
    MOZ_ASSERT((x.isNumber() && y.isNumber()) ||
               (x.isBigInt() && y.isBigInt()));
  }

  // Yield to the JIT trampoline (or js::array_sort) if the comparator is a JS
  // function we can call more efficiently from JIT code.
  auto kind = d->comparatorKind();
  if (MOZ_LIKELY(kind != ArraySortData::ComparatorKind::Unoptimized)) {
    d->setComparatorArgs(x, y);
    return (kind == ArraySortData::ComparatorKind::JSSameRealmNoUnderflow)
               ? ArraySortResult::CallJSSameRealmNoUnderflow
               : ArraySortResult::CallJS;
  }
  return CallComparatorSlow(d, x, y);
}

static MOZ_ALWAYS_INLINE bool RvalIsLessOrEqual(ArraySortData* data,
                                                bool* lessOrEqual) {
  // https://tc39.es/ecma262/#sec-comparearrayelements
  // 23.1.3.30.2 CompareArrayElements ( x, y, comparefn )
  //
  // https://tc39.es/ecma262/#sec-comparetypedarrayelements
  // 23.2.4.7 CompareTypedArrayElements ( x, y, comparefn )
  //
  // Note: CompareTypedArrayElements step 2 is identical to CompareArrayElements
  // step 4.

  // Fast path for int32 return values.
  Value rval = data->comparatorReturnValue();
  if (MOZ_LIKELY(rval.isInt32())) {
    *lessOrEqual = rval.toInt32() <= 0;
    return true;
  }

  // Step 4.a.
  Rooted<Value> rvalRoot(data->cx(), rval);
  double d;
  if (MOZ_UNLIKELY(!ToNumber(data->cx(), rvalRoot, &d))) {
    return false;
  }

  // Step 4.b-c.
  *lessOrEqual = std::isnan(d) ? true : (d <= 0);
  return true;
}

// TimSort detects strictly descending runs, so equal elements are never
// reversed and binary insertion keeps equal elements in their original order.
static MOZ_ALWAYS_INLINE bool RvalIsStrictlyLess(ArraySortData* data,
                                                 bool* less) {
  Value rval = data->comparatorReturnValue();
  if (MOZ_LIKELY(rval.isInt32())) {
    *less = rval.toInt32() < 0;
    return true;
  }
  Rooted<Value> rvalRoot(data->cx(), rval);
  double result;
  if (!ToNumber(data->cx(), rvalRoot, &result)) {
    return false;
  }
  *less = !std::isnan(result) && result < 0;
  return true;
}

static MOZ_ALWAYS_INLINE void CopyValues(Value* out, const Value* list,
                                         uint32_t start, uint32_t end) {
  for (uint32_t i = start; i <= end; i++) {
    out[i] = list[i];
  }
}

namespace chromium_sort {

inline bool Compare(ArraySortData* d, Value x, Value y, bool strictlyLess,
                    bool* out) {
  if (CallComparatorSlow(d, x, y) != ArraySortResult::Done) {
    return false;
  }
  return strictlyLess ? RvalIsStrictlyLess(d, out) : RvalIsLessOrEqual(d, out);
}

inline bool TypedArrayMergeSort(ArraySortData* d,
                                ArraySortData::ValueVector& vec,
                                uint32_t scratch, uint32_t lo, uint32_t hi) {
  if (hi - lo <= 1) {
    return true;
  }
  uint32_t mid = lo + ((hi - lo) >> 1);
  if (!TypedArrayMergeSort(d, vec, scratch, lo, mid) ||
      !TypedArrayMergeSort(d, vec, scratch, mid, hi)) {
    return false;
  }
  for (uint32_t idx = lo; idx < hi; idx++) {
    vec[scratch + idx] = vec[idx];
  }
  uint32_t i = lo;
  uint32_t j = mid;
  uint32_t k = lo;
  while (i < mid && j < hi) {
    bool lessOrEqual = false;
    if (!Compare(d, vec[scratch + i], vec[scratch + j], false, &lessOrEqual)) {
      return false;
    }
    vec[k++] = lessOrEqual ? vec[scratch + i++] : vec[scratch + j++];
  }
  while (i < mid) {
    vec[k++] = vec[scratch + i++];
  }
  while (j < hi) {
    vec[k++] = vec[scratch + j++];
  }
  return true;
}

inline bool BinaryInsertionSort(ArraySortData* d,
                                ArraySortData::ValueVector& vec, uint32_t lo,
                                uint32_t start, uint32_t hi) {
  Rooted<Value> pivot(d->cx());
  for (uint32_t i = start; i < hi; i++) {
    pivot = vec[i];
    uint32_t l = lo;
    uint32_t r = i;
    while (l < r) {
      uint32_t m = l + ((r - l) >> 1);
      bool less = false;
      if (!Compare(d, pivot, vec[m], true, &less)) {
        return false;
      }
      if (less) {
        r = m;
      } else {
        l = m + 1;
      }
    }
    for (uint32_t j = i; j > l; j--) {
      vec[j] = vec[j - 1];
    }
    vec[l] = pivot;
  }
  return true;
}

inline bool CountAndMakeRun(ArraySortData* d, ArraySortData::ValueVector& vec,
                            uint32_t lo, uint32_t hi, uint32_t* lenOut) {
  uint32_t runHi = lo + 1;
  if (runHi == hi) {
    *lenOut = 1;
    return true;
  }
  bool descending = false;
  if (!Compare(d, vec[runHi], vec[lo], true, &descending)) {
    return false;
  }
  runHi++;
  if (descending) {
    while (runHi < hi) {
      bool less = false;
      if (!Compare(d, vec[runHi], vec[runHi - 1], true, &less)) {
        return false;
      }
      if (!less) {
        break;
      }
      runHi++;
    }
    for (uint32_t l = lo, r = runHi - 1; l < r; l++, r--) {
      Value tmp = vec[l];
      vec[l] = vec[r];
      vec[r] = tmp;
    }
  } else {
    while (runHi < hi) {
      bool less = false;
      if (!Compare(d, vec[runHi], vec[runHi - 1], true, &less)) {
        return false;
      }
      if (less) {
        break;
      }
      runHi++;
    }
  }
  *lenOut = runHi - lo;
  return true;
}

inline bool GallopRight(ArraySortData* d, ArraySortData::ValueVector& vec,
                        Handle<Value> key, uint32_t base, uint32_t len,
                        uint32_t hint, uint32_t* out) {
  uint32_t lastOfs = 0;
  uint32_t ofs = 1;
  bool less = false;
  if (!Compare(d, key, vec[base + hint], true, &less)) {
    return false;
  }
  if (less) {
    uint32_t maxOfs = hint + 1;
    while (ofs < maxOfs) {
      if (!Compare(d, key, vec[base + hint - ofs], true, &less)) {
        return false;
      }
      if (!less) {
        break;
      }
      lastOfs = ofs;
      uint32_t nextOfs = (ofs << 1) + 1;
      ofs = (nextOfs <= ofs || nextOfs > maxOfs) ? maxOfs : nextOfs;
    }
    if (ofs > maxOfs) {
      ofs = maxOfs;
    }
    uint32_t tmp = lastOfs;
    lastOfs = hint - ofs;
    ofs = hint - tmp;
  } else {
    uint32_t maxOfs = len - hint;
    while (ofs < maxOfs) {
      if (!Compare(d, key, vec[base + hint + ofs], true, &less)) {
        return false;
      }
      if (less) {
        break;
      }
      lastOfs = ofs;
      uint32_t nextOfs = (ofs << 1) + 1;
      ofs = (nextOfs <= ofs || nextOfs > maxOfs) ? maxOfs : nextOfs;
    }
    if (ofs > maxOfs) {
      ofs = maxOfs;
    }
    lastOfs += hint;
    ofs += hint;
  }
  // Note: lastOfs can wrap to UINT32_MAX when hint - ofs == -1; ++lastOfs wraps
  // cleanly back to 0.
  lastOfs++;
  while (lastOfs < ofs) {
    uint32_t m = lastOfs + ((ofs - lastOfs) >> 1);
    if (!Compare(d, key, vec[base + m], true, &less)) {
      return false;
    }
    if (less) {
      ofs = m;
    } else {
      lastOfs = m + 1;
    }
  }
  *out = ofs;
  return true;
}

inline bool GallopLeft(ArraySortData* d, ArraySortData::ValueVector& vec,
                       Handle<Value> key, uint32_t base, uint32_t len,
                       uint32_t hint, uint32_t* out) {
  uint32_t lastOfs = 0;
  uint32_t ofs = 1;
  bool less = false;
  if (!Compare(d, vec[base + hint], key, true, &less)) {
    return false;
  }
  if (less) {
    uint32_t maxOfs = len - hint;
    while (ofs < maxOfs) {
      if (!Compare(d, vec[base + hint + ofs], key, true, &less)) {
        return false;
      }
      if (!less) {
        break;
      }
      lastOfs = ofs;
      uint32_t nextOfs = (ofs << 1) + 1;
      ofs = (nextOfs <= ofs || nextOfs > maxOfs) ? maxOfs : nextOfs;
    }
    if (ofs > maxOfs) {
      ofs = maxOfs;
    }
    lastOfs += hint;
    ofs += hint;
  } else {
    uint32_t maxOfs = hint + 1;
    while (ofs < maxOfs) {
      if (!Compare(d, vec[base + hint - ofs], key, true, &less)) {
        return false;
      }
      if (less) {
        break;
      }
      lastOfs = ofs;
      uint32_t nextOfs = (ofs << 1) + 1;
      ofs = (nextOfs <= ofs || nextOfs > maxOfs) ? maxOfs : nextOfs;
    }
    if (ofs > maxOfs) {
      ofs = maxOfs;
    }
    uint32_t tmp = lastOfs;
    lastOfs = hint - ofs;
    ofs = hint - tmp;
  }
  lastOfs++;
  while (lastOfs < ofs) {
    uint32_t m = lastOfs + ((ofs - lastOfs) >> 1);
    if (!Compare(d, vec[base + m], key, true, &less)) {
      return false;
    }
    if (less) {
      lastOfs = m + 1;
    } else {
      ofs = m;
    }
  }
  *out = ofs;
  return true;
}

inline bool MergeLow(ArraySortData* d, ArraySortData::ValueVector& vec,
                     uint32_t scratch, uint32_t baseA, uint32_t lenA,
                     uint32_t baseB, uint32_t lenB, int32_t* minGallop) {
  for (uint32_t i = 0; i < lenA; i++) {
    vec[scratch + i] = vec[baseA + i];
  }
  uint32_t cA = 0;
  uint32_t cB = baseB;
  uint32_t dest = baseA;
  vec[dest++] = vec[cB++];
  if (--lenB == 0) {
    for (uint32_t i = 0; i < lenA; i++) {
      vec[dest + i] = vec[scratch + cA + i];
    }
    return true;
  }
  if (lenA == 1) {
    for (uint32_t i = 0; i < lenB; i++) {
      vec[dest + i] = vec[cB + i];
    }
    vec[dest + lenB] = vec[scratch + cA];
    return true;
  }

  int32_t mg = *minGallop;
  Rooted<Value> key(d->cx());
  while (true) {
    int32_t countA = 0;
    int32_t countB = 0;
    do {
      bool less = false;
      if (!Compare(d, vec[cB], vec[scratch + cA], true, &less)) {
        return false;
      }
      if (less) {
        vec[dest++] = vec[cB++];
        countB++;
        countA = 0;
        if (--lenB == 0) {
          goto done;
        }
      } else {
        vec[dest++] = vec[scratch + cA++];
        countA++;
        countB = 0;
        if (--lenA == 1) {
          goto done;
        }
      }
    } while ((countA | countB) < mg);

    do {
      uint32_t gA = 0;
      key = vec[cB];
      if (!GallopRight(d, vec, key, scratch + cA, lenA, 0, &gA)) {
        return false;
      }
      countA = int32_t(gA);
      if (gA != 0) {
        for (uint32_t i = 0; i < gA; i++) {
          vec[dest + i] = vec[scratch + cA + i];
        }
        dest += gA;
        cA += gA;
        lenA -= gA;
        if (lenA <= 1) {
          goto done;
        }
      }
      vec[dest++] = vec[cB++];
      if (--lenB == 0) {
        goto done;
      }

      uint32_t gB = 0;
      key = vec[scratch + cA];
      if (!GallopLeft(d, vec, key, cB, lenB, 0, &gB)) {
        return false;
      }
      countB = int32_t(gB);
      if (gB != 0) {
        for (uint32_t i = 0; i < gB; i++) {
          vec[dest + i] = vec[cB + i];
        }
        dest += gB;
        cB += gB;
        lenB -= gB;
        if (lenB == 0) {
          goto done;
        }
      }
      vec[dest++] = vec[scratch + cA++];
      if (--lenA == 1) {
        goto done;
      }
      mg--;
    } while (countA >= 7 || countB >= 7);
    if (mg < 0) {
      mg = 0;
    }
    mg += 2;
  }

done:
  *minGallop = mg < 1 ? 1 : mg;
  if (lenA == 1) {
    for (uint32_t i = 0; i < lenB; i++) {
      vec[dest + i] = vec[cB + i];
    }
    vec[dest + lenB] = vec[scratch + cA];
  } else {
    for (uint32_t i = 0; i < lenA; i++) {
      vec[dest + i] = vec[scratch + cA + i];
    }
  }
  return true;
}

inline bool MergeHigh(ArraySortData* d, ArraySortData::ValueVector& vec,
                      uint32_t scratch, uint32_t baseA, uint32_t lenA,
                      uint32_t baseB, uint32_t lenB, int32_t* minGallop) {
  for (uint32_t i = 0; i < lenB; i++) {
    vec[scratch + i] = vec[baseB + i];
  }
  int64_t cA = int64_t(baseA) + int64_t(lenA) - 1;
  int64_t cB = int64_t(lenB) - 1;
  int64_t dest = int64_t(baseB) + int64_t(lenB) - 1;
  vec[dest--] = vec[cA--];
  if (--lenA == 0) {
    for (uint32_t i = 0; i < lenB; i++) {
      vec[dest - int64_t(lenB) + 1 + i] = vec[scratch + i];
    }
    return true;
  }
  if (lenB == 1) {
    for (uint32_t i = 0; i < lenA; i++) {
      vec[dest - i] = vec[cA - i];
    }
    vec[dest - int64_t(lenA)] = vec[scratch + cB];
    return true;
  }

  int32_t mg = *minGallop;
  Rooted<Value> key(d->cx());
  while (true) {
    int32_t countA = 0;
    int32_t countB = 0;
    do {
      bool less = false;
      if (!Compare(d, vec[scratch + cB], vec[cA], true, &less)) {
        return false;
      }
      if (less) {
        vec[dest--] = vec[cA--];
        countA++;
        countB = 0;
        if (--lenA == 0) {
          goto done;
        }
      } else {
        vec[dest--] = vec[scratch + cB--];
        countB++;
        countA = 0;
        if (--lenB == 1) {
          goto done;
        }
      }
    } while ((countA | countB) < mg);

    do {
      uint32_t posA = 0;
      key = vec[scratch + cB];
      if (!GallopRight(d, vec, key, baseA, lenA, lenA - 1, &posA)) {
        return false;
      }
      uint32_t gA = lenA - posA;
      countA = int32_t(gA);
      if (gA != 0) {
        dest -= int64_t(gA);
        cA -= int64_t(gA);
        lenA -= gA;
        for (uint32_t i = gA; i >= 1; i--) {
          vec[dest + i] = vec[cA + i];
        }
        if (lenA == 0) {
          goto done;
        }
      }
      vec[dest--] = vec[scratch + cB--];
      if (--lenB == 1) {
        goto done;
      }

      uint32_t posB = 0;
      key = vec[cA];
      if (!GallopLeft(d, vec, key, scratch, lenB, lenB - 1, &posB)) {
        return false;
      }
      uint32_t gB = lenB - posB;
      countB = int32_t(gB);
      if (gB != 0) {
        dest -= int64_t(gB);
        cB -= int64_t(gB);
        lenB -= gB;
        for (uint32_t i = gB; i >= 1; i--) {
          vec[dest + i] = vec[scratch + cB + i];
        }
        if (lenB <= 1) {
          goto done;
        }
      }
      vec[dest--] = vec[cA--];
      if (--lenA == 0) {
        goto done;
      }
      mg--;
    } while (countA >= 7 || countB >= 7);
    if (mg < 0) {
      mg = 0;
    }
    mg += 2;
  }

done:
  *minGallop = mg < 1 ? 1 : mg;
  if (lenB == 1) {
    dest -= int64_t(lenA);
    cA -= int64_t(lenA);
    for (uint32_t i = lenA; i >= 1; i--) {
      vec[dest + i] = vec[cA + i];
    }
    vec[dest] = vec[scratch + cB];
  } else {
    for (uint32_t i = 0; i < lenB; i++) {
      vec[dest - int64_t(lenB) + 1 + i] = vec[scratch + i];
    }
  }
  return true;
}

inline bool MergeRuns(ArraySortData* d, ArraySortData::ValueVector& vec,
                      uint32_t scratch, uint32_t baseA, uint32_t lenA,
                      uint32_t baseB, uint32_t lenB, int32_t* minGallop) {
  Rooted<Value> key(d->cx(), vec[baseB]);
  uint32_t k = 0;
  if (!GallopRight(d, vec, key, baseA, lenA, 0, &k)) {
    return false;
  }
  baseA += k;
  lenA -= k;
  if (lenA == 0) {
    return true;
  }
  key = vec[baseA + lenA - 1];
  if (!GallopLeft(d, vec, key, baseB, lenB, lenB - 1, &lenB)) {
    return false;
  }
  if (lenB == 0) {
    return true;
  }
  if (lenA <= lenB) {
    return MergeLow(d, vec, scratch, baseA, lenA, baseB, lenB, minGallop);
  }
  return MergeHigh(d, vec, scratch, baseA, lenA, baseB, lenB, minGallop);
}

inline uint32_t NodePower(uint32_t s1, uint32_t e1, uint32_t e2, uint32_t n) {
  uint64_t a = ((uint64_t(s1) + uint64_t(e1)) << 30) / n;
  uint64_t b = ((uint64_t(e1) + uint64_t(e2)) << 30) / n;
  uint32_t diff = uint32_t(a ^ b);
  return uint32_t(std::countl_zero(diff));
}

inline bool ArrayPowerSort(ArraySortData* d, ArraySortData::ValueVector& vec,
                           uint32_t denseLen) {
  // Compact non-undefined values before sorting so holes and explicit
  // undefineds never shift binary-insertion or run boundaries.
  uint32_t n = 0;
  for (uint32_t r = 0; r < denseLen; r++) {
    if (!vec[r].isUndefined()) {
      if (n != r) {
        vec[n] = vec[r];
      }
      n++;
    }
  }
  for (uint32_t u = n; u < denseLen; u++) {
    vec[u].setUndefined();
  }
  if (n < 2) {
    return true;
  }
  if (n < 16) {
    return BinaryInsertionSort(d, vec, 0, 1, n);
  }

  uint32_t chunks = 1;
  while (uint64_t(n) >= uint64_t(64) * chunks) {
    chunks <<= 1;
  }
  uint32_t q = n / chunks;
  uint32_t rem = n % chunks;
  uint32_t acc = 0;

  auto getRun = [&](uint32_t lo, uint32_t* lenOut) -> bool {
    uint32_t curLen = 0;
    if (!CountAndMakeRun(d, vec, lo, n, &curLen)) {
      return false;
    }
    acc += rem;
    uint32_t mr = q;
    if (acc >= chunks) {
      acc -= chunks;
      mr++;
    }
    if (curLen < mr) {
      uint32_t force = std::min<uint32_t>(n - lo, mr);
      if (!BinaryInsertionSort(d, vec, lo, lo + curLen, lo + force)) {
        return false;
      }
      curLen = force;
    }
    *lenOut = curLen;
    return true;
  };

  struct PendingRun {
    uint32_t base;
    uint32_t len;
    uint32_t power;
  };
  static constexpr size_t MaxPendingRuns = 64;
  PendingRun stack[MaxPendingRuns];
  uint32_t sp = 0;
  int32_t minGallop = 7;

  uint32_t s1 = 0;
  uint32_t len1 = 0;
  if (!getRun(0, &len1)) {
    return false;
  }
  uint32_t e1 = s1 + len1;

  while (e1 < n) {
    uint32_t len2 = 0;
    if (!getRun(e1, &len2)) {
      return false;
    }
    uint32_t e2 = e1 + len2;
    uint32_t p = NodePower(s1, e1, e2, n);
    while (sp > 0 && stack[sp - 1].power > p) {
      PendingRun prev = stack[--sp];
      if (!MergeRuns(d, vec, denseLen, prev.base, prev.len, s1, e1 - s1,
                     &minGallop)) {
        return false;
      }
      s1 = prev.base;
    }
    MOZ_ASSERT(sp < std::size(stack));
    stack[sp++] = {s1, e1 - s1, p};
    s1 = e1;
    e1 = e2;
  }

  // Match V8's final merge order: prefer merging the last two runs, unless
  // the preceding run is shorter than the last one and merging it first
  // keeps the final merges balanced.
  PendingRun runs[MaxPendingRuns + 1];
  uint32_t runCount = 0;
  for (uint32_t i = 0; i < sp; i++) {
    runs[runCount++] = stack[i];
  }
  runs[runCount++] = {s1, e1 - s1, 0};
  while (runCount > 1) {
    uint32_t index = runCount - 2;
    if (index > 0 && runs[index - 1].len < runs[index + 1].len) {
      --index;
    }
    if (!MergeRuns(d, vec, denseLen, runs[index].base, runs[index].len,
                   runs[index + 1].base, runs[index + 1].len, &minGallop)) {
      return false;
    }
    runs[index].len += runs[index + 1].len;
    for (uint32_t i = index + 1; i + 1 < runCount; i++) {
      runs[i] = runs[i + 1];
    }
    --runCount;
  }
  return true;
}

}  // namespace chromium_sort

// static
template <ArraySortKind Kind>
ArraySortResult ArraySortData::sortWithComparatorShared(ArraySortData* d) {
  auto& vec = d->vec;

  // This function is like a generator that is called repeatedly from the JIT
  // trampoline or js::array_sort. Resume the sorting algorithm where we left
  // off before calling the comparator.
  switch (d->state) {
    case State::Initial:
      break;
    case State::CompactRunDirection:
      goto compact_run_direction;
    case State::CompactRunScan:
      goto compact_run_scan;
    case State::CompactBinaryInsertion:
      goto compact_binary_insertion;
    case State::InsertionSortCall1:
      goto insertion_sort_call1;
    case State::InsertionSortCall2:
      goto insertion_sort_call2;
    case State::MergeSortCall1:
      goto merge_sort_call1;
    case State::MergeSortCall2:
      goto merge_sort_call2;
  }

  d->list = vec.begin();

  // Compact-source realms that are not Chromium themselves (Galileo) keep the
  // tiny-array sorting that predates chromiumProfile(). Larger arrays and
  // TypedArrays continue through this engine's native merge sort below.
  if (Kind == ArraySortKind::Array && d->denseLen < 64 &&
      d->cx()->realm()->creationOptions().compactNativeFunctionSource() &&
      !d->cx()->realm()->creationOptions().chromiumProfile()) {
    if (d->denseLen < 2) {
      return ArraySortResult::Done;
    }
    if (d->denseLen < 16) {
      d->k = 1;
      goto compact_insertion_start;
    }
    {
      ArraySortResult result = MaybeYieldToComparator<Kind>(d, vec[1], vec[0]);
      if (result != ArraySortResult::Done) {
        d->state = State::CompactRunDirection;
        return result;
      }
    }
  compact_run_direction:
    if (!RvalIsStrictlyLess(d, &d->compactRunDescending_)) {
      return ArraySortResult::Failure;
    }
    for (d->k = 2; d->k < d->denseLen; d->k++) {
      {
        ArraySortResult result =
            MaybeYieldToComparator<Kind>(d, vec[d->k], vec[d->k - 1]);
        if (result != ArraySortResult::Done) {
          d->state = State::CompactRunScan;
          return result;
        }
      }
    compact_run_scan: {
      bool less;
      if (!RvalIsStrictlyLess(d, &less)) {
        return ArraySortResult::Failure;
      }
      if (less != d->compactRunDescending_) {
        break;
      }
    }
    }
    if (d->compactRunDescending_) {
      std::reverse(vec.begin(), vec.begin() + d->k);
    }
  compact_insertion_start:
    for (d->i = d->k; d->i < d->denseLen; d->i++) {
      d->item = vec[d->i];
      d->start = 0;
      d->end = d->i;
      while (d->start < d->end) {
        d->mid = d->start + (d->end - d->start) / 2;
        {
          ArraySortResult result =
              MaybeYieldToComparator<Kind>(d, d->item, vec[d->mid]);
          if (result != ArraySortResult::Done) {
            d->state = State::CompactBinaryInsertion;
            return result;
          }
        }
      compact_binary_insertion: {
        bool less;
        if (!RvalIsStrictlyLess(d, &less)) {
          return ArraySortResult::Failure;
        }
        if (less) {
          d->end = d->mid;
        } else {
          d->start = d->mid + 1;
        }
      }
      }
      for (d->j = d->i; d->j > d->start; d->j--) {
        vec[d->j] = vec[d->j - 1];
      }
      vec[d->start] = d->item;
    }
    return ArraySortResult::Done;
  }

  // Match V8's comparator call order in Chromium compatibility realms:
  // PowerSort with balanced run sizing for Arrays (compacting out explicit
  // undefineds first) and top-down recursive merge sort for TypedArrays.
  if (d->cx()->realm()->creationOptions().chromiumProfile()) {
    bool ok;
    if constexpr (Kind == ArraySortKind::Array) {
      ok = chromium_sort::ArrayPowerSort(d, vec, d->denseLen);
    } else {
      ok = chromium_sort::TypedArrayMergeSort(d, vec, d->denseLen, 0,
                                              d->denseLen);
    }
    d->list = vec.begin();
    return ok ? ArraySortResult::Done : ArraySortResult::Failure;
  }

  // Use insertion sort for small arrays.
  if (d->denseLen <= InsertionSortMaxLength) {
    for (d->i = 1; d->i < d->denseLen; d->i++) {
      d->item = vec[d->i];
      d->j = d->i - 1;
      do {
        {
          ArraySortResult res =
              MaybeYieldToComparator<Kind>(d, vec[d->j], d->item);
          if (res != ArraySortResult::Done) {
            d->state = State::InsertionSortCall1;
            return res;
          }
        }
      insertion_sort_call1:
        bool lessOrEqual;
        if (!RvalIsLessOrEqual(d, &lessOrEqual)) {
          return ArraySortResult::Failure;
        }
        if (lessOrEqual) {
          break;
        }
        vec[d->j + 1] = vec[d->j];
      } while (d->j-- > 0);
      vec[d->j + 1] = d->item;
    }
  } else {
    static constexpr size_t InitialWindowSize = 4;

    // Use insertion sort for initial ranges.
    for (d->start = 0; d->start < d->denseLen - 1;
         d->start += InitialWindowSize) {
      d->end =
          std::min<uint32_t>(d->start + InitialWindowSize - 1, d->denseLen - 1);
      for (d->i = d->start + 1; d->i <= d->end; d->i++) {
        d->item = vec[d->i];
        d->j = d->i - 1;
        do {
          {
            ArraySortResult res =
                MaybeYieldToComparator<Kind>(d, vec[d->j], d->item);
            if (res != ArraySortResult::Done) {
              d->state = State::InsertionSortCall2;
              return res;
            }
          }
        insertion_sort_call2:
          bool lessOrEqual;
          if (!RvalIsLessOrEqual(d, &lessOrEqual)) {
            return ArraySortResult::Failure;
          }
          if (lessOrEqual) {
            break;
          }
          vec[d->j + 1] = vec[d->j];
        } while (d->j-- > d->start);
        vec[d->j + 1] = d->item;
      }
    }

    // Merge sort. Set d->out to scratch space initially.
    d->out = vec.begin() + d->denseLen;
    for (d->windowSize = InitialWindowSize; d->windowSize < d->denseLen;
         d->windowSize *= 2) {
      for (d->start = 0; d->start < d->denseLen;
           d->start += 2 * d->windowSize) {
        // The midpoint between the two subarrays.
        d->mid = d->start + d->windowSize - 1;

        // To keep from going over the edge.
        d->end = std::min<uint32_t>(d->start + 2 * d->windowSize - 1,
                                    d->denseLen - 1);

        // Merge comparator-sorted slices list[start..<=mid] and
        // list[mid+1..<=end], storing the merged sequence in out[start..<=end].

        // Skip lopsided runs to avoid doing useless work.
        if (d->mid >= d->end) {
          CopyValues(d->out, d->list, d->start, d->end);
          continue;
        }

        // Skip calling the comparator if the sub-list is already sorted.
        {
          ArraySortResult res = MaybeYieldToComparator<Kind>(
              d, d->list[d->mid], d->list[d->mid + 1]);
          if (res != ArraySortResult::Done) {
            d->state = State::MergeSortCall1;
            return res;
          }
        }
      merge_sort_call1:
        bool lessOrEqual;
        if (!RvalIsLessOrEqual(d, &lessOrEqual)) {
          return ArraySortResult::Failure;
        }
        if (lessOrEqual) {
          CopyValues(d->out, d->list, d->start, d->end);
          continue;
        }

        d->i = d->start;
        d->j = d->mid + 1;
        d->k = d->start;

        while (d->i <= d->mid && d->j <= d->end) {
          {
            ArraySortResult res =
                MaybeYieldToComparator<Kind>(d, d->list[d->i], d->list[d->j]);
            if (res != ArraySortResult::Done) {
              d->state = State::MergeSortCall2;
              return res;
            }
          }
        merge_sort_call2:
          bool lessOrEqual;
          if (!RvalIsLessOrEqual(d, &lessOrEqual)) {
            return ArraySortResult::Failure;
          }
          d->out[d->k++] = lessOrEqual ? d->list[d->i++] : d->list[d->j++];
        }

        // Empty out any remaining elements. Use local variables to let the
        // compiler generate more efficient code.
        Value* out = d->out;
        Value* list = d->list;
        uint32_t k = d->k;
        uint32_t mid = d->mid;
        uint32_t end = d->end;
        for (uint32_t i = d->i; i <= mid; i++) {
          out[k++] = list[i];
        }
        for (uint32_t j = d->j; j <= end; j++) {
          out[k++] = list[j];
        }
      }

      // Swap both lists.
      std::swap(d->list, d->out);
    }
  }

  return ArraySortResult::Done;
}

}  // namespace js

#endif /* builtin_Sorting_inl_h */
