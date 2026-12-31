// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the identities of include/umbra/base/identity/identity.h, the numbers
// that only name a thing.
//
// At compile time, the tests check that an identity is neither another kind's
// identity nor a raw number. They also check that each has the width of the
// number it comes from, in a network message, in sysfs or in the CUDA runtime.
// At run time, they check that an identity is written as its number.

#include "umbra/base/identity/identity.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <format>
#include <type_traits>

namespace umbra::base::identity {
namespace {

// Holds when `left == right` compiles.
template <typename Left, typename Right>
concept Comparable =
    requires(const Left& left, const Right& right) { left == right; };

// Takes a render node.
void TakeRenderNode(RenderNodeId /*render_node*/) {}

// Takes a NUMA node.
void TakeNumaNode(NumaNode /*node*/) {}

// A NUMA node is no render node, and neither is a raw number.
static_assert(std::is_invocable_v<decltype(&TakeRenderNode), RenderNodeId>);
static_assert(!std::is_invocable_v<decltype(&TakeRenderNode), NumaNode>);
static_assert(!std::is_invocable_v<decltype(&TakeRenderNode), std::uint32_t>);

// A CUDA ordinal is no NUMA node, and a raw number is neither.
static_assert(std::is_invocable_v<decltype(&TakeNumaNode), NumaNode>);
static_assert(!std::is_invocable_v<decltype(&TakeNumaNode), CudaOrdinal>);
static_assert(!std::is_invocable_v<decltype(&TakeNumaNode), int>);
static_assert(!std::is_convertible_v<int, CudaOrdinal>);
static_assert(!std::is_convertible_v<CudaOrdinal, int>);

// An identity compares with its own kind only.
static_assert(Comparable<RenderNodeId, RenderNodeId>);
static_assert(!Comparable<RenderNodeId, std::uint32_t>);
static_assert(!Comparable<NumaNode, CudaOrdinal>);

// The widths that the wire, sysfs and the CUDA runtime hold.
static_assert(sizeof(RenderNodeId) == sizeof(std::uint32_t));
static_assert(std::is_same_v<std::underlying_type_t<NumaNode>, std::int32_t>);
static_assert(
    std::is_same_v<std::underlying_type_t<CudaOrdinal>, std::int32_t>);

// No render node has the id of no render node: the ids start at 1.
static_assert(kNoRenderNode == RenderNodeId{0});
static_assert(kNoRenderNode != RenderNodeId{1});

// An identity is written as its number, with the options of an integer.
TEST(IdentityTest, IsWrittenAsItsNumber) {
  EXPECT_EQ(std::format("{}", RenderNodeId{3}), "3");
  EXPECT_EQ(std::format("cpu{}", NumaNode{1}), "cpu1");
  EXPECT_EQ(std::format("{:>3}", CudaOrdinal{2}), "  2");
}

// Calls the functions the static assertions only name, so that each is
// used.
TEST(IdentityTest, TakesEachKindInItsPlace) {
  TakeRenderNode(RenderNodeId{2});
  TakeNumaNode(NumaNode{0});
}

}  // namespace
}  // namespace umbra::base::identity
