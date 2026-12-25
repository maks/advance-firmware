/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 */

#include "System/FileSystem/FileSystemMath.h"
#include "doctest/doctest.h"
#include <cstdint>
#include <cstdio>
#include <limits>

TEST_CASE("Signed seeks preserve backward and end-relative offsets") {
  uint64_t target = 0;
  REQUIRE(FileSystemMath::ResolveSignedSeek(100, 1000, -25, SEEK_CUR, target));
  CHECK(target == 75);
  REQUIRE(FileSystemMath::ResolveSignedSeek(100, 1000, -25, SEEK_END, target));
  CHECK(target == 975);
  REQUIRE(FileSystemMath::ResolveSignedSeek(100, 1000, 25, SEEK_SET, target));
  CHECK(target == 25);

  CHECK_FALSE(
      FileSystemMath::ResolveSignedSeek(10, 100, -11, SEEK_CUR, target));
  CHECK_FALSE(FileSystemMath::ResolveSignedSeek(
      0, 100, std::numeric_limits<int64_t>::min(), SEEK_END, target));
  CHECK_FALSE(FileSystemMath::ResolveSignedSeek(0, 0, 0, 12345, target));
}

TEST_CASE("Unsigned seeks support offsets above four GiB and reject overflow") {
  uint64_t target = 0;
  constexpr uint64_t aboveFourGiB = uint64_t{1} << 32;
  REQUIRE(FileSystemMath::ResolveUnsignedSeek(10, 100, aboveFourGiB, SEEK_SET,
                                              target));
  CHECK(target == aboveFourGiB);
  REQUIRE(FileSystemMath::ResolveUnsignedSeek(aboveFourGiB, 100, 20, SEEK_CUR,
                                              target));
  CHECK(target == aboveFourGiB + 20);
  REQUIRE(FileSystemMath::ResolveUnsignedSeek(10, aboveFourGiB, 20, SEEK_END,
                                              target));
  CHECK(target == aboveFourGiB + 20);

  CHECK_FALSE(FileSystemMath::ResolveUnsignedSeek(
      1, 0, std::numeric_limits<uint64_t>::max(), SEEK_CUR, target));
  CHECK_FALSE(FileSystemMath::ResolveUnsignedSeek(0, 0, 0, -1, target));
}

TEST_CASE("Write sizes are checked before multiplication") {
  uint32_t length = 0;
  REQUIRE(FileSystemMath::CheckedWriteLength(16, 32, length));
  CHECK(length == 512);
  REQUIRE(FileSystemMath::CheckedWriteLength(0, 0, length));
  CHECK(length == 0);
  CHECK_FALSE(FileSystemMath::CheckedWriteLength(-1, 1, length));
  CHECK_FALSE(FileSystemMath::CheckedWriteLength(1, -1, length));
  CHECK_FALSE(FileSystemMath::CheckedWriteLength(
      std::numeric_limits<int32_t>::max(), std::numeric_limits<int32_t>::max(),
      length));
}

TEST_CASE("Block ranges use checked arithmetic above four GiB") {
  constexpr uint64_t capacity = (uint64_t{1} << 32) + 512;
  CHECK(FileSystemMath::RangeWithin(capacity - 1, 1, capacity));
  CHECK(FileSystemMath::RangeWithin(capacity, 0, capacity));
  CHECK_FALSE(FileSystemMath::RangeWithin(capacity, 1, capacity));
  CHECK_FALSE(FileSystemMath::RangeWithin(capacity - 1, 2, capacity));
  CHECK(FileSystemMath::RangeWithin(0, 0, 0));

  uint64_t start = 0;
  uint64_t resolvedCapacity = 0;
  constexpr uint32_t blocks = (uint32_t{1} << 23) + 1;
  REQUIRE(FileSystemMath::ResolveBlockRange(0, 0, 512, blocks, 512, start,
                                            resolvedCapacity));
  CHECK(resolvedCapacity == capacity);
  REQUIRE(FileSystemMath::ResolveBlockRange(blocks - 1, 511, 1, blocks, 512,
                                            start, resolvedCapacity));
  CHECK(start == capacity - 1);
  CHECK(FileSystemMath::ResolveBlockRange(blocks, 0, 0, blocks, 512, start,
                                          resolvedCapacity));
  CHECK(start == capacity);
  CHECK_FALSE(FileSystemMath::ResolveBlockRange(blocks - 1, 511, 2, blocks, 512,
                                                start, resolvedCapacity));
  CHECK_FALSE(FileSystemMath::ResolveBlockRange(blocks, 0, 1, blocks, 512,
                                                start, resolvedCapacity));
  CHECK_FALSE(FileSystemMath::ResolveBlockRange(0, 0, 1, 0, 512, start,
                                                resolvedCapacity));
  CHECK_FALSE(FileSystemMath::ResolveBlockRange(0, 0, 1, 1, 0, start,
                                                resolvedCapacity));
  CHECK_FALSE(FileSystemMath::ResolveBlockRange(0, 512, 1, blocks, 512, start,
                                                resolvedCapacity));
}
