// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks at compile time that the algebra of include/umbra/core/index.h
// rejects what has no meaning: two indices added, an index or a count of
// one tag mixed with one of another, and a raw number taken for either. It
// then checks at run time the operations that do compile, on values worked
// by hand.

#include "umbra/core/index.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <type_traits>

namespace umbra::core {
namespace {

// The frames of a test, counted in 32 bits.
struct Frame {
  using Rep = std::uint32_t;
};

// The passes of a test, counted in 16 bits.
struct Pass {
  using Rep = std::uint16_t;
};

using FrameIndex = Index<Frame>;
using FrameCount = Count<Frame>;
using PassIndex = Index<Pass>;
using PassCount = Count<Pass>;

// Whether `left + right` compiles.
template <typename Left, typename Right>
concept Addable =
    requires(const Left& left, const Right& right) { left + right; };

// Whether `left - right` compiles.
template <typename Left, typename Right>
concept Subtractable =
    requires(const Left& left, const Right& right) { left - right; };

// Whether `left < right` compiles.
template <typename Left, typename Right>
concept Orderable =
    requires(const Left& left, const Right& right) { left < right; };

// Two indices do not add; an index steps by a count, and two indices are a
// count apart.
static_assert(!Addable<FrameIndex, FrameIndex>);
static_assert(
    std::is_same_v<decltype(FrameIndex() + FrameCount()), FrameIndex>);
static_assert(
    std::is_same_v<decltype(FrameIndex() - FrameIndex()), FrameCount>);

// Two tags do not mix.
static_assert(!Addable<FrameIndex, PassCount>);
static_assert(!Subtractable<FrameIndex, PassIndex>);
static_assert(!Orderable<FrameIndex, PassIndex>);
static_assert(!Addable<FrameCount, PassCount>);
static_assert(!Orderable<FrameCount, PassCount>);

// An index and a count of one tag are not each other.
static_assert(!Orderable<FrameIndex, FrameCount>);
static_assert(!std::is_convertible_v<FrameCount, FrameIndex>);

// A raw number is neither.
static_assert(!Addable<FrameIndex, std::uint32_t>);
static_assert(!std::is_convertible_v<std::uint32_t, FrameIndex>);
static_assert(!std::is_convertible_v<std::uint32_t, FrameCount>);

// Each is laid out as its tag's number.
static_assert(sizeof(FrameIndex) == sizeof(std::uint32_t));
static_assert(sizeof(PassCount) == sizeof(std::uint16_t));

TEST(IndexTest, StepsByACount) {
  EXPECT_EQ(FrameIndex(10) + FrameCount(5), FrameIndex(15));
  FrameIndex frame(3);
  EXPECT_EQ(frame++, FrameIndex(3));
  EXPECT_EQ(++frame, FrameIndex(5));
}

TEST(IndexTest, IsACountFromAnEarlierIndex) {
  EXPECT_EQ(FrameIndex(15) - FrameIndex(10), FrameCount(5));
  EXPECT_EQ(PassIndex(7) - PassIndex(7), PassCount(0));
}

TEST(IndexTest, IsOrdered) {
  EXPECT_LT(FrameIndex(1), FrameIndex(2));
  EXPECT_GE(FrameIndex(2), FrameIndex(2));
}

TEST(IndexTest, NamesItsPositionInAnArray) {
  const std::array<char, 3> letters{'a', 'b', 'c'};
  EXPECT_EQ(letters.at(PassIndex(2).Position()), 'c');
  EXPECT_EQ(FrameIndex(42).Value(), 42U);
}

TEST(CountTest, AddsAndCompares) {
  EXPECT_EQ(PassCount(3) + PassCount(4), PassCount(7));
  PassCount total(1);
  total += PassCount(2);
  EXPECT_EQ(total.Value(), 3U);
  EXPECT_LT(PassCount(3), PassCount(4));
}

#ifndef NDEBUG

// An index before the one it is subtracted from is no count: a debug build
// aborts rather than wrap.
TEST(IndexDeathTest, AbortsOnACountFromALaterIndex) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(static_cast<void>(FrameIndex(1) - FrameIndex(2)),
               "fatal: invariant broken: .*earlier");
}

#endif

}  // namespace
}  // namespace umbra::core
