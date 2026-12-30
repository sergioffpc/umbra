// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The messages of a frame's learning phase (include/umbra/contract/pass/
// learning.h), between the coordinator node and its own render node, and the
// guiding field that every render node renders the frame with.
// include/umbra/network/protocol/protocol.h lays out the other messages, and
// says how a payload is written.
//
//   own render node                       coordinator node
//          ◀── kLearn, round 0 ───────────
//          ─── kSamples, kSamples, ... ──▶  trains
//          ◀── kField, kField, ... ───────  the field for round 1
//          ◀── kLearn, round 1 ───────────
//          ─── kSamples, kSamples, ... ──▶  trains
//                     ...                   up to the last round
//   every render node ◀── kField, kField, ... the field for the render
//
// In a run with a display, the own render node also sends each camera's
// small image after each round, in kSmallImage messages before the round's
// last kSamples. The coordinator node shows it until the frame's own pixels
// replace it.
//
// The samples of a round, a field and a small image cross in chunks of at
// most 256 KiB, by the chunked transfer of
// include/umbra/network/protocol/chunks.h, which says why. This file gives
// each of the three its element, its two limits and its messages:
//
//   what crosses   element       most in a chunk          most in all
//   a field        a byte        kFieldChunkBytes         kMostFieldBytes
//   a small image  a float       kSmallImageChunkFloats   kMostSmallImageFloats
//   a round's      a light       kSamplesPerChunk         no limit: see below
//   samples        sample
//
// A field and a small image are each one array, which the receiver needs
// whole: ChunksOf cuts it, and a FieldAssembly or a SmallImageAssembly puts it
// back together. The samples of a round are not one array. The devices send
// them part by part as they trace, and the coordinator node keeps each chunk's
// samples as the chunk comes. So each part is cut into chunks that say more
// follow, a last chunk with no sample ends the round once it is traced, and
// no assembly holds the round.

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/network/protocol/chunks.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::protocol {

// kLearn: the coordinator node asks its own render node to trace a round of
// the frame's learning phase, with the field of the last kField of use
// kLearning, or with none in round 0.
struct LearnRound {
  // The frame. The render node traces only the frame it renders.
  base::quantity::FrameIndex frame;
  // The round.
  contract::pass::RoundIndex round;
  // The products whose cameras the round traces, by index, each once.
  std::vector<base::quantity::ProductIndex> products;
  // Whether the render node sends the round's small images, for the
  // coordinator node's display.
  contract::pass::ImageUse images = contract::pass::ImageUse::kNone;
};

// What a guiding field of kField is for.
enum class FieldUse : std::uint8_t {
  // The own render node traces the next round of the learning phase with
  // it.
  kLearning,
  // Every render node renders the frame's products with it.
  kRendering,
};

// kField: a guiding field, as the bytes that Open PGL exported
// (include/umbra/base/bridge/openpgl/field.h). The render node checks the
// bytes before a device reads them
// (include/umbra/render/backend/guiding/field_arrays.h).
struct FieldMessage {
  // The frame of the field.
  base::quantity::FrameIndex frame;
  // What the field is for.
  FieldUse use = FieldUse::kRendering;
  // The field's bytes. Empty for kRendering says that the frame renders
  // unguided.
  std::vector<std::byte> bytes;
};

// The most bytes of a field that one kField carries, as a film chunk carries
// planes.
inline constexpr std::uint64_t kFieldChunkBytes = kFilmChunkBytes;

// The most bytes of a whole field: 64 MiB. A field of a large scene holds
// thousands of regions of up to 32 lobes, a few MiB, so the limit leaves room
// for more. A FieldAssembly refuses a field that grows past it.
inline constexpr std::uint64_t kMostFieldBytes =
    64U * base::quantity::kMiB.Value();

// The most bytes of light samples that one kSamples carries, as a film chunk
// carries planes.
inline constexpr std::uint64_t kSampleChunkBytes = kFilmChunkBytes;

// The bytes of one light sample on the wire: nine float32 numbers.
inline constexpr std::uint64_t kLightSampleBytes = 9 * sizeof(float);

// The most light samples that one kSamples carries.
inline constexpr std::uint64_t kSamplesPerChunk =
    kSampleChunkBytes / kLightSampleBytes;

// kField: a part of a field (FieldMessage), in the order of its bytes. A field
// goes as one chunk or more, each of at most kFieldChunkBytes, the last one
// kLast. An empty field is one kLast chunk with no bytes.
struct FieldChunk {
  // The frame of the field.
  base::quantity::FrameIndex frame;
  // What the field is for.
  FieldUse use = FieldUse::kRendering;
  // Whether this is the field's last chunk.
  ChunkPart part = ChunkPart::kLast;
  // The chunk's bytes.
  std::vector<std::byte> bytes;
};

// The chunks that `field` crosses in, in order (see FieldChunk).
[[nodiscard]] std::vector<FieldChunk> ChunksOf(const FieldMessage& field);

// Puts the chunks of a field back together, in the order they come on one
// connection, as an Assembly does. One field comes at a time.
class FieldAssembly {
 public:
  // Takes `chunk`. Returns the field once its last chunk has come, and none
  // before. Fails with kInvalidArgument, and forgets the field, when the
  // chunk is of another frame or use than the chunks before it, when the
  // field grows past kMostFieldBytes, or when a field for a round is empty.
  [[nodiscard]] std::expected<std::optional<FieldMessage>, base::core::Error>
  Add(FieldChunk chunk);

 private:
  // What a chunk names its field by: the frame, and what the field is for.
  using Head = std::pair<base::quantity::FrameIndex, FieldUse>;
  // The field so far.
  Assembly<kMostFieldBytes, Head, std::byte> chunks_;
};

// kSamples: light samples of a round of the learning phase, from the own
// render node. A round's samples come in chunks of at most kSamplesPerChunk
// samples, so that a heartbeat waits little behind them. Each sample keeps the
// rules of contract::pass::LightSample.
struct SampleChunk {
  // The frame.
  base::quantity::FrameIndex frame;
  // The round.
  contract::pass::RoundIndex round;
  // The passes of the round traced so far, over every camera. With kLast, it
  // is every pass of the round.
  base::quantity::PassCount traced;
  // Whether this is the round's last chunk.
  ChunkPart part = ChunkPart::kMore;
  // The samples.
  std::vector<contract::pass::LightSample> samples;
};

// A camera's small image after a round of a learning phase, for the
// coordinator node's display (contract::pass::ImageUse::kDisplay).
struct SmallImageMessage {
  // The frame.
  base::quantity::FrameIndex frame;
  // The round traced last.
  contract::pass::RoundIndex round;
  // The product whose camera the small image is of.
  base::quantity::ProductIndex product;
  // The image's pixels, as contract::pass::FrameGuidance::Show gives them:
  // contract::pass::kSmallImageChannels floats for each pixel of its data
  // window, row by row.
  std::vector<float> pixels;
};

// The most floats of a small image that one kSmallImage carries, as a film
// chunk carries planes.
inline constexpr std::uint64_t kSmallImageChunkFloats =
    kFilmChunkBytes / sizeof(float);

// The most floats of a whole small image: 64 MiB of them. The small image of
// an 8K product, overscan included, holds well under 10 million. A
// SmallImageAssembly refuses an image that grows past it.
inline constexpr std::uint64_t kMostSmallImageFloats =
    64U * base::quantity::kMiB.Value() / sizeof(float);

// kSmallImage: a part of a small image (SmallImageMessage), in the order of
// its floats. An image goes as one chunk or more, each of at most
// kSmallImageChunkFloats floats, the last one kLast. Every float is finite.
struct SmallImageChunk {
  // The frame.
  base::quantity::FrameIndex frame;
  // The round traced last.
  contract::pass::RoundIndex round;
  // The product whose camera the small image is of.
  base::quantity::ProductIndex product;
  // Whether this is the image's last chunk.
  ChunkPart part = ChunkPart::kLast;
  // The chunk's floats.
  std::vector<float> pixels;
};

// The chunks that `image` crosses in, in order (see SmallImageChunk).
[[nodiscard]] std::vector<SmallImageChunk> ChunksOf(
    const SmallImageMessage& image);

// Puts the chunks of a small image back together, in the order they come on
// one connection, as an Assembly does. One image comes at a time.
class SmallImageAssembly {
 public:
  // Takes `chunk`. Returns the image once its last chunk has come, and none
  // before. Fails with kInvalidArgument, and forgets the image, when the
  // chunk is of another frame, round or product than the chunks before it,
  // or when the image grows past kMostSmallImageFloats.
  [[nodiscard]] std::expected<std::optional<SmallImageMessage>,
                              base::core::Error>
  Add(SmallImageChunk chunk);

 private:
  // What a chunk names its image by: the frame, the round and the product.
  using Head =
      std::tuple<base::quantity::FrameIndex, contract::pass::RoundIndex,
                 base::quantity::ProductIndex>;
  // The image so far.
  Assembly<kMostSmallImageFloats, Head, float> chunks_;
};

// Each sends its struct on `connection`, as the message of the struct's kind.
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const LearnRound& round);
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const FieldChunk& chunk);
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const SampleChunk& chunk);
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const SmallImageChunk& chunk);

// Each reads the payload of a message of its kind. A payload that is cut
// short, has bytes left over, or holds a value out of range fails with
// kInvalidArgument.
[[nodiscard]] std::expected<LearnRound, base::core::Error> ReadLearn(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<FieldChunk, base::core::Error> ReadField(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<SampleChunk, base::core::Error> ReadSamples(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<SmallImageChunk, base::core::Error> ReadSmallImage(
    std::span<const std::byte> payload);

}  // namespace umbra::network::protocol

UMBRA_ASSUME_NONNULL_END
