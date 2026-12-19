// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the tags of include/umbra/base/quantity/numbered.h.
//
// At compile time, the tests check that what a run numbers does not mix: a
// frame, a render product, a sample pass, a sample and a total of passes.
// They check each tag's width, which the wire and the files rely on.
//
// At run time, the tests check the named conversions between the tags, on
// values worked by hand.

#include "umbra/base/quantity/numbered.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <type_traits>

#include "umbra/base/quantity/index.h"

namespace umbra::base::quantity {
namespace {

// Holds when `left == right` compiles.
template <typename Left, typename Right>
concept Comparable =
    requires(const Left& left, const Right& right) { left == right; };

// Holds when `left + right` compiles.
template <typename Left, typename Right>
concept Addable =
    requires(const Left& left, const Right& right) { left + right; };

// Takes a frame, then a pass. A call with the two swapped must not compile.
void TakeFrameThenPass(FrameIndex /*frame*/, PassIndex /*pass*/) {}

// Takes the first pass of a range, then how many passes it holds.
void TakeFirstThenSize(PassIndex /*first*/, PassCount /*size*/) {}

// A frame is no pass, no product and no raw number.
static_assert(
    std::is_invocable_v<decltype(&TakeFrameThenPass), FrameIndex, PassIndex>);
static_assert(
    !std::is_invocable_v<decltype(&TakeFrameThenPass), PassIndex, FrameIndex>);
static_assert(!std::is_invocable_v<decltype(&TakeFrameThenPass), ProductIndex,
                                   PassIndex>);
static_assert(!std::is_invocable_v<decltype(&TakeFrameThenPass), std::uint32_t,
                                   std::uint32_t>);

// A pass's index is no count of passes.
static_assert(
    std::is_invocable_v<decltype(&TakeFirstThenSize), PassIndex, PassCount>);
static_assert(
    !std::is_invocable_v<decltype(&TakeFirstThenSize), PassCount, PassIndex>);

// The kinds do not compare with each other.
static_assert(Comparable<FrameIndex, FrameIndex>);
static_assert(!Comparable<FrameIndex, ProductIndex>);
static_assert(!Comparable<PassCount, SampleCount>);
static_assert(!Comparable<PassCount, PassTotal>);

// A total takes a count of passes only through TotalOf.
static_assert(!Addable<PassTotal, PassCount>);
static_assert(!std::is_convertible_v<PassCount, PassTotal>);
static_assert(!std::is_constructible_v<PassCount, PassTotal>);

// The widths that the wire and the files hold.
static_assert(sizeof(FrameIndex) == sizeof(std::uint32_t));
static_assert(sizeof(ProductIndex) == sizeof(std::uint32_t));
static_assert(sizeof(PassIndex) == sizeof(std::uint32_t));
static_assert(sizeof(PassCount) == sizeof(std::uint32_t));
static_assert(sizeof(SampleCount) == sizeof(std::uint32_t));
static_assert(sizeof(PassTotal) == sizeof(std::uint64_t));

// A product has as many passes as samples per pixel, and a batch of passes
// adds as many samples to each pixel. 64 samples per pixel are 64 passes,
// and 8 passes are 8 samples.
TEST(NumberedTest, CountsOnePassASample) {
  EXPECT_EQ(PassesOf(SampleCount(64)), PassCount(64));
  EXPECT_EQ(SamplesIn(PassCount(8)), SampleCount(8));
}

// Counts of passes sum into a total that 32 bits do not hold. Two products
// of 3 000 000 000 passes each sum to 6 000 000 000 passes.
TEST(NumberedTest, SumsPassesIntoAWiderTotal) {
  PassTotal total;
  total += TotalOf(PassCount(3'000'000'000U));
  total += TotalOf(PassCount(3'000'000'000U));
  EXPECT_EQ(total.Value(), 6'000'000'000U);
}

// Calls the functions the static assertions only name, so that each is
// used.
TEST(NumberedTest, TakesEachKindInItsPlace) {
  TakeFrameThenPass(FrameIndex(1), PassIndex(2));
  TakeFirstThenSize(PassIndex(0), PassCount(4));
}

}  // namespace
}  // namespace umbra::base::quantity
