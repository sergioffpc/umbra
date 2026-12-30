// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The chunked transfer: a long array that crosses a connection as several
// small messages, and is put back together at the other end. This file owns
// it. A guiding field, the light samples of a round and a small image cross
// this way (include/umbra/network/protocol/learning_messages.h).
//
// The problem. A connection carries whole messages, one at a time
// (include/umbra/network/transport/connection.h). While a large one goes,
// nothing else does. A heartbeat waits behind it, and the other end hears
// nothing until the message is whole. The guiding field of a large scene holds
// a few MiB. On a slow or shared link, one message of it could take longer
// than kSilence, and the receiver would hold the sender lost
// (include/umbra/network/protocol/liveness.h).
//
// The solution. The sender cuts the array into chunks. Each chunk crosses as a
// small message of its own. So other messages go between two chunks, and each
// chunk is a sign of life. Every chunk says whether more follow (ChunkPart).
// Here an array of 10 elements crosses in chunks of at most 4:
//
//   the array   │ 0 1 2 3 4 5 6 7 8 9 │
//
//   chunk 1     │ 0 1 2 3 │               more follow
//   chunk 2             │ 4 5 6 7 │       more follow
//   chunk 3                     │ 8 9 │   the last
//
// An array with no element still crosses, as one last chunk with none. The
// receiver learns from it that the array is whole, and empty.
//
// The receiver adds each chunk to the array so far (Assembly). A connection
// delivers its messages in the order in which they were sent, so the chunks
// carry no number. Each chunk names what it is part of, its head: for a field,
// the frame and what the field is for. The receiver trusts no chunk, and
// refuses two:
//
// - A chunk whose head is not that of the chunks before it. It is part of
//   another array.
// - A chunk that makes the array larger than the most elements that an array
//   of its kind may hold. A sender that never says "last" would otherwise
//   fill the receiver's memory.
//
// After it refuses a chunk, the assembly forgets the array so far.
//
// The parameters. Each kind of array has two limits and an element type: the
// most elements of one chunk, the most elements of a whole array, and what an
// element is. CutIntoChunks and Assembly take them as template parameters, the
// limit first. learning_messages.h gives the three kinds their numbers, and
// their messages.
//
// A partial film crosses in chunks too, by a transfer of its own
// (include/umbra/network/protocol/film_sender.h). Its header says how many
// floats follow, its chunks are read out of planes that are never one array,
// and each of them ends at the end of a pixel.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::protocol {

// Whether a chunk is the last of the array it is part of.
enum class ChunkPart : std::uint8_t {
  // More chunks follow.
  kMore,
  // Every chunk has come: the array is whole.
  kLast,
};

// One chunk of an array: its elements, and whether it is the last. It views
// the array, which outlives it.
template <typename Element>
struct ChunkSpan {
  // The chunk's elements, in the array's order.
  std::span<const Element> elements;
  // Whether this is the array's last chunk.
  ChunkPart part = ChunkPart::kLast;
};

// The chunks that `array` crosses in, in order, each of at most
// `most_per_chunk` elements. Every chunk but the last holds `most_per_chunk`
// elements, and says that more follow. An array with no element is one last
// chunk with none. The chunks view `array`, which outlives them.
template <std::uint64_t most_per_chunk, typename Element>
[[nodiscard]] std::vector<ChunkSpan<Element>> CutIntoChunks(
    std::span<const Element> array UMBRA_LIFETIMEBOUND) {
  static_assert(most_per_chunk > 0, "a chunk holds an element at least");
  std::vector<ChunkSpan<Element>> chunks;
  std::span<const Element> rest = array;
  // An array with no element still makes its one chunk.
  while (chunks.empty() || !rest.empty()) {
    const std::span<const Element> elements =
        rest.first(std::min<std::size_t>(most_per_chunk, rest.size()));
    rest = rest.subspan(elements.size());
    chunks.push_back({
        .elements = elements,
        .part = rest.empty() ? ChunkPart::kLast : ChunkPart::kMore,
    });
  }
  return chunks;
}

// Puts the chunks of an array back together, in the order in which they come
// on one connection. One array comes at a time. An array holds at most
// `most_per_array` elements, in however many chunks. `Head` is what a chunk
// names the array by, and two heads compare with ==.
template <std::uint64_t most_per_array, typename Head, typename Element>
class Assembly {
 public:
  // Takes a chunk of the array that `head` names: `elements`, and `part`,
  // which says whether the chunk is the last. Returns the array once its last
  // chunk has come, and none before. Fails with kInvalidArgument, and forgets
  // the array so far, when `head` is not the head of the chunks before it, or
  // when the chunk makes the array larger than `most_per_array` elements.
  [[nodiscard]] std::expected<std::optional<std::vector<Element>>,
                              base::core::Error>
  Add(const Head& head, ChunkPart part, std::span<const Element> elements) {
    // Takes the head and the array so far out of the assembly, which is then
    // as it is between two arrays. A refusal and a whole array both leave it
    // so: the next chunk starts a new array. Only a chunk that more follow
    // puts the head and the array back, at the end.
    const std::optional<Head> begun = std::exchange(head_, std::nullopt);
    std::vector<Element> array = std::exchange(array_, {});
    if (begun.has_value() && !(*begun == head)) {
      return std::unexpected(
          base::core::Error(base::core::ErrorCode::kInvalidArgument,
                            "the chunk does not continue the chunks before "
                            "it"));
    }
    if (elements.size() > most_per_array - array.size()) {
      return std::unexpected(base::core::Error(
          base::core::ErrorCode::kInvalidArgument,
          std::format("the chunk makes its array larger than {} elements",
                      most_per_array)));
    }
    array.insert(array.end(), elements.begin(), elements.end());
    if (part == ChunkPart::kLast) {
      return array;
    }
    head_ = head;
    array_ = std::move(array);
    return std::nullopt;
  }

 private:
  // The head of the array so far, from its first chunk, or none between two
  // arrays.
  std::optional<Head> head_;
  // The elements of the array so far. Empty between two arrays.
  std::vector<Element> array_;
};

}  // namespace umbra::network::protocol

UMBRA_ASSUME_NONNULL_END
