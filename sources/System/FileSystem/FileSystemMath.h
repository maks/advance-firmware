/*
 * SPDX-License-Identifier: BSD-3-Clause AND GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#ifndef _FILE_SYSTEM_MATH_H_
#define _FILE_SYSTEM_MATH_H_

#include <climits>
#include <cstdint>
#include <cstdio>
#include <limits>

namespace FileSystemMath {

inline bool CheckedAdd(uint64_t base, uint64_t offset, uint64_t &result) {
  if (offset > std::numeric_limits<uint64_t>::max() - base) {
    return false;
  }
  result = base + offset;
  return true;
}

inline bool ResolveSignedSeek(uint64_t current, uint64_t size, int64_t offset,
                              int32_t whence, uint64_t &target) {
  uint64_t base = 0;
  switch (whence) {
  case SEEK_SET:
    base = 0;
    break;
  case SEEK_CUR:
    base = current;
    break;
  case SEEK_END:
    base = size;
    break;
  default:
    return false;
  }

  if (offset >= 0) {
    return CheckedAdd(base, static_cast<uint64_t>(offset), target);
  }

  // Written this way so INT64_MIN does not overflow when negated.
  const uint64_t magnitude = static_cast<uint64_t>(-(offset + 1)) + uint64_t{1};
  if (magnitude > base) {
    return false;
  }
  target = base - magnitude;
  return true;
}

inline bool ResolveUnsignedSeek(uint64_t current, uint64_t size,
                                uint64_t offset, int32_t whence,
                                uint64_t &target) {
  switch (whence) {
  case SEEK_SET:
    target = offset;
    return true;
  case SEEK_CUR:
    return CheckedAdd(current, offset, target);
  case SEEK_END:
    return CheckedAdd(size, offset, target);
  default:
    return false;
  }
}

inline bool CheckedWriteLength(int32_t size, int32_t count, uint32_t &length) {
  if (size < 0 || count < 0) {
    return false;
  }
  const uint64_t product =
      static_cast<uint64_t>(size) * static_cast<uint64_t>(count);
  // The public Write API returns int; never accept a length that cannot be
  // represented by a successful return value.
  if (product > static_cast<uint64_t>(INT32_MAX)) {
    return false;
  }
  length = static_cast<uint32_t>(product);
  return true;
}

inline bool RangeWithin(uint64_t start, uint64_t length, uint64_t capacity) {
  return start <= capacity && length <= capacity - start;
}

inline bool ResolveBlockRange(uint32_t lba, uint32_t offset, uint32_t length,
                              uint32_t blockCount, uint32_t blockSize,
                              uint64_t &start, uint64_t &capacity) {
  if (blockCount == 0 || blockSize == 0 || offset >= blockSize) {
    return false;
  }
  capacity = static_cast<uint64_t>(blockCount) * blockSize;
  const uint64_t sectorStart = static_cast<uint64_t>(lba) * blockSize;
  return CheckedAdd(sectorStart, offset, start) &&
         RangeWithin(start, length, capacity);
}

} // namespace FileSystemMath

#endif // _FILE_SYSTEM_MATH_H_
