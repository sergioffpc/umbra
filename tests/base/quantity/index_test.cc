// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests what an index and a count can do (include/umbra/base/quantity/index.h).
//
// At compile time, the tests check that what has no meaning does not compile:
//
// - two indices added;
// - an index or a count of one tag mixed with one of another tag;
// - a raw number taken for an index or a count.
//
// At run time, the tests check the operations that do compile, on values worked
// by hand.

#include "umbra/base/quantity/index.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <type_traits>

namespace umbra::base::quantity {
namespace {

// Is the tag of a test's frames, counted in 32 bits.
struct Frame {
  using Rep = std::uint32_t;
};

// Is the tag of a test's passes, counted in 16 bits.
struct Pass {
  using Rep = std::uint16_t;
};

using FrameIndex = Index<Frame>;
using FrameCount = Count<Frame>;
using PassIndex = Index<Pass>;
using PassCount = Count<Pass>;

// Holds when `left + right` compiles.
template <typename Left, typename Right>
concept Addable =
    requires(const Left& left, const Right& right) { left + right; };

// Holds when `left - right` compiles.
template <typename Left, typename Right>
concept Subtractable =
    requires(const Left& left, const Right& right) { left - right; };

// Holds when `left < right` compiles.
template <typename Left, typename Right>
concept Orderable =
    requires(const Left& left, const Right& right) { left < right; };

// Two indices do not add. An index steps by a count, and two indices are
// a count apart.
static_assert(!Addable<FrameIndex, FrameIndex>);
static_assert(
    std::is_same_v<decltype(FrameIndex() + FrameCount()), FrameIndex>);
static_assert(
    std::is_same_v<decltype(FrameIndex() - FrameIndex()), FrameCount>);

// Two tags do not mix.
static_assert(!Addable<FrameIndex, PassCount>);
static_assert(!Subtractable<FrameCount, PassCount>);
static_assert(
    std::is_same_v<decltype(FrameCount() - FrameCount()), FrameCount>);
static_assert(!Subtractable<FrameIndex, PassIndex>);
static_assert(!Orderable<FrameIndex, PassIndex>);
static_assert(!Addable<FrameCount, PassCount>);
static_assert(!Orderable<FrameCount, PassCount>);

// An index and a count of one tag are not each other.
static_assert(!Orderable<FrameIndex, FrameCount>);
static_assert(!std::is_convertible_v<FrameCount, FrameIndex>);

// A raw number is neither an index nor a count.
static_assert(!Addable<FrameIndex, std::uint32_t>);
static_assert(!std::is_convertible_v<std::uint32_t, FrameIndex>);
static_assert(!std::is_convertible_v<std::uint32_t, FrameCount>);

// Each is laid out as its tag's number.
static_assert(sizeof(FrameIndex) == sizeof(std::uint32_t));
static_assert(sizeof(PassCount) == sizeof(std::uint16_t));

// An index steps by a count, and by one. Frame 10 plus 5 frames is frame
// 15. Frame 3 steps to 4, then to 5.
TEST(IndexTest, StepsByACount) {
  EXPECT_EQ(FrameIndex(10) + FrameCount(5), FrameIndex(15));
  FrameIndex frame(3);
  EXPECT_EQ(frame++, FrameIndex(3));
  EXPECT_EQ(++frame, FrameIndex(5));
}

// Two indices are a count apart. Frame 15 minus frame 10 is 5 frames. An
// index minus itself is 0.
TEST(IndexTest, IsACountFromAnEarlierIndex) {
  EXPECT_EQ(FrameIndex(15) - FrameIndex(10), FrameCount(5));
  EXPECT_EQ(PassIndex(7) - PassIndex(7), PassCount(0));
}

// Indices of one tag are ordered: frame 1 is before frame 2.
TEST(IndexTest, IsOrdered) {
  EXPECT_LT(FrameIndex(1), FrameIndex(2));
  EXPECT_GE(FrameIndex(2), FrameIndex(2));
}

// An index gives its position in an array, and its raw number. Pass 2
// subscripts the third letter. Frame 42 reads back as 42.
TEST(IndexTest, NamesItsPositionInAnArray) {
  const std::array<char, 3> letters{'a', 'b', 'c'};
  EXPECT_EQ(letters.at(PassIndex(2).Position()), 'c');
  EXPECT_EQ(FrameIndex(42).Value(), 42U);
}

// Counts of one tag add and compare. 3 passes and 4 passes are 7 passes,
// and 3 passes are fewer than 4.
TEST(CountTest, AddsAndCompares) {
  EXPECT_EQ(PassCount(3) + PassCount(4), PassCount(7));
  PassCount total(1);
  total += PassCount(2);
  EXPECT_EQ(total.Value(), 3U);
  EXPECT_LT(PassCount(3), PassCount(4));
}

// A count takes away one no larger. 7 passes without 3 are 4 passes, and a
// count without itself is 0.
TEST(CountTest, TakesAwayACountNoLarger) {
  EXPECT_EQ(PassCount(7) - PassCount(3), PassCount(4));
  PassCount left(5);
  left -= PassCount(5);
  EXPECT_EQ(left, PassCount(0));
}

#ifndef NDEBUG

// A count taken from a smaller one is no count. A debug build aborts rather
// than wrap. The case takes 2 passes from 1.
TEST(CountDeathTest, AbortsOnACountTakenFromASmallerOne) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(static_cast<void>(PassCount(1) - PassCount(2)),
               "fatal: invariant broken: .*no smaller");
}

// A later index subtracted from an earlier one is no count. A debug build
// aborts rather than wrap. The case subtracts frame 2 from frame 1.
TEST(IndexDeathTest, AbortsOnACountFromALaterIndex) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(static_cast<void>(FrameIndex(1) - FrameIndex(2)),
               "fatal: invariant broken: .*earlier");
}

#endif

}  // namespace
}  // namespace umbra::base::quantity
