// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the chunked transfer (include/umbra/network/protocol/chunks.h): an
// array of elements that crosses as small chunks, and is put back together.
// The field, the light samples and the small images of a learning phase all
// cross through it, so the tests use arrays of plain numbers and small limits.
// They check four properties:
//
// - The chunks hold the array's elements in order, each chunk at most its
//   limit, and only the last one says that it is the last.
// - An array with no element still crosses, as one last chunk.
// - An assembly gives the array back once its last chunk has come, and not
//   before.
// - An assembly refuses a chunk of another array, and an array that grows past
//   its limit. It then starts the next array from nothing.

#include "umbra/network/protocol/chunks.h"

#include <gtest/gtest.h>

#include <optional>
#include <span>
#include <string>
#include <vector>

#include "umbra/base/core/error.h"

namespace umbra::network::protocol {
namespace {

// The parts of `chunks`, in order.
std::vector<ChunkPart> PartsOf(const std::vector<ChunkSpan<int>>& chunks) {
  std::vector<ChunkPart> parts;
  for (const ChunkSpan<int>& chunk : chunks) {
    parts.push_back(chunk.part);
  }
  return parts;
}

// The elements of `chunks`, one chunk after another.
std::vector<int> ElementsOf(const std::vector<ChunkSpan<int>>& chunks) {
  std::vector<int> elements;
  for (const ChunkSpan<int>& chunk : chunks) {
    elements.insert(elements.end(), chunk.elements.begin(),
                    chunk.elements.end());
  }
  return elements;
}

// An array of 10 elements crosses in chunks of at most 4: two full chunks that
// say more follow, and a last one of 2. Together they hold the array in order.
TEST(ChunksTest, AnArrayIsCutIntoChunksOfAtMostItsLimit) {
  const std::vector<int> array{0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
  const auto chunks = CutIntoChunks<4>(std::span<const int>(array));
  ASSERT_EQ(chunks.size(), 3U);
  EXPECT_EQ(chunks.at(0).elements.size(), 4U);
  EXPECT_EQ(chunks.at(1).elements.size(), 4U);
  EXPECT_EQ(chunks.at(2).elements.size(), 2U);
  EXPECT_EQ(PartsOf(chunks),
            (std::vector<ChunkPart>{ChunkPart::kMore, ChunkPart::kMore,
                                    ChunkPart::kLast}));
  EXPECT_EQ(ElementsOf(chunks), array);
}

// An array that fills its chunks exactly ends with a full last chunk, and no
// empty one follows it.
TEST(ChunksTest, AnArrayThatFillsItsChunksEndsWithAFullOne) {
  const std::vector<int> array{0, 1, 2, 3, 4, 5, 6, 7};
  const auto chunks = CutIntoChunks<4>(std::span<const int>(array));
  ASSERT_EQ(chunks.size(), 2U);
  EXPECT_EQ(chunks.back().elements.size(), 4U);
  EXPECT_EQ(PartsOf(chunks),
            (std::vector<ChunkPart>{ChunkPart::kMore, ChunkPart::kLast}));
}

// An array with no element is one last chunk with none. The receiver learns
// from it that the array is whole, and empty.
TEST(ChunksTest, AnArrayWithNoElementIsOneLastChunk) {
  const auto chunks = CutIntoChunks<4>(std::span<const int>());
  ASSERT_EQ(chunks.size(), 1U);
  EXPECT_TRUE(chunks.front().elements.empty());
  EXPECT_EQ(chunks.front().part, ChunkPart::kLast);
}

// An assembly gives the array back once its last chunk has come, and none
// before. The array of 10 crosses in three chunks.
TEST(ChunksTest, AnAssemblyGivesTheArrayBackAfterItsLastChunk) {
  const std::vector<int> array{0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
  Assembly<16, std::string, int> assembly;
  std::optional<std::vector<int>> whole;
  for (const ChunkSpan<int>& chunk :
       CutIntoChunks<4>(std::span<const int>(array))) {
    EXPECT_FALSE(whole.has_value());
    auto added = assembly.Add("array", chunk.part, chunk.elements);
    ASSERT_TRUE(added.has_value()) << added.error().message();
    whole = *std::move(added);
  }
  ASSERT_TRUE(whole.has_value());
  EXPECT_EQ(*whole, array);
}

// An assembly takes one array after another. The second array has another
// head, and holds nothing of the first.
TEST(ChunksTest, AnAssemblyTakesOneArrayAfterAnother) {
  Assembly<16, std::string, int> assembly;
  const std::vector<int> first{1, 2};
  const std::vector<int> second{3};
  const auto one = assembly.Add("first", ChunkPart::kLast, first);
  ASSERT_TRUE(one.has_value() && one->has_value());
  const auto two = assembly.Add("second", ChunkPart::kLast, second);
  ASSERT_TRUE(two.has_value() && two->has_value());
  EXPECT_EQ(**two, second);
}

// An array with no element comes back as an empty array, not as no array.
TEST(ChunksTest, AnAssemblyGivesAnEmptyArrayBack) {
  Assembly<16, std::string, int> assembly;
  const auto whole = assembly.Add("array", ChunkPart::kLast, {});
  ASSERT_TRUE(whole.has_value() && whole->has_value());
  EXPECT_TRUE((*whole)->empty());
}

// An assembly refuses a chunk whose head is not that of the chunks before
// it: the chunk is part of another array. It forgets the array it held, so
// the next chunk starts an array from nothing.
TEST(ChunksTest, AnAssemblyRefusesAChunkOfAnotherArrayAndForgetsItsOwn) {
  Assembly<16, std::string, int> assembly;
  const std::vector<int> held{1, 2};
  const std::vector<int> other{3};
  const auto first = assembly.Add("array", ChunkPart::kMore, held);
  ASSERT_TRUE(first.has_value());
  EXPECT_FALSE(first->has_value());
  const auto refused = assembly.Add("another", ChunkPart::kLast, other);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code(), base::core::ErrorCode::kInvalidArgument);

  const auto next = assembly.Add("another", ChunkPart::kLast, other);
  ASSERT_TRUE(next.has_value() && next->has_value());
  EXPECT_EQ(**next, other);
}

// An assembly refuses an array that grows past its limit. A sender that never
// says "last" would otherwise fill the receiver's memory. An array of exactly
// the limit is whole.
TEST(ChunksTest, AnAssemblyRefusesAnArrayThatGrowsPastItsLimit) {
  Assembly<5, std::string, int> assembly;
  const std::vector<int> four{1, 2, 3, 4};
  const std::vector<int> two{5, 6};
  const std::vector<int> one{5};
  ASSERT_TRUE(assembly.Add("array", ChunkPart::kMore, four).has_value());
  const auto refused = assembly.Add("array", ChunkPart::kLast, two);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code(), base::core::ErrorCode::kInvalidArgument);

  ASSERT_TRUE(assembly.Add("array", ChunkPart::kMore, four).has_value());
  const auto whole = assembly.Add("array", ChunkPart::kLast, one);
  ASSERT_TRUE(whole.has_value() && whole->has_value());
  EXPECT_EQ((*whole)->size(), 5U);
}

}  // namespace
}  // namespace umbra::network::protocol
