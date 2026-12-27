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
//          ◀── kField, for round 1 ───────
//          ◀── kLearn, round 1 ───────────
//          ─── kSamples, kSamples, ... ──▶  trains
//   every render node ◀── kField, for the render
//
// The samples of a round come in chunks, so that a heartbeat waits little
// behind them. A field goes whole, in one message of its own kind, whose limit
// is far above that of the other messages (transport::kFieldPayloadBytes).

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/learning.h"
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

// The most bytes of light samples that one kSamples carries, as a film chunk
// carries planes.
inline constexpr std::uint64_t kSampleChunkBytes = kFilmChunkBytes;

// The bytes of one light sample on the wire: nine float32 numbers.
inline constexpr std::uint64_t kLightSampleBytes = 9 * sizeof(float);

// Whether a kSamples is the last of its round.
enum class RoundPart : std::uint8_t {
  // More samples of the round follow.
  kMore,
  // Every sample of the round has come: the round is traced.
  kLast,
};

// kSamples: light samples of a round of the learning phase, from the own
// render node. A round's samples come in chunks of at most kSampleChunkBytes,
// so that a heartbeat waits little behind them. Each sample keeps the rules of
// contract::pass::LightSample.
struct SampleChunk {
  // The frame.
  base::quantity::FrameIndex frame;
  // The round.
  contract::pass::RoundIndex round;
  // The passes of the round traced so far, over every camera. With kLast, it
  // is every pass of the round.
  base::quantity::PassCount traced;
  // Whether this is the round's last chunk.
  RoundPart part = RoundPart::kMore;
  // The samples.
  std::vector<contract::pass::LightSample> samples;
};

// Each sends its struct on `connection`, as the message of the struct's kind.
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const LearnRound& round);
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const FieldMessage& field);
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const SampleChunk& chunk);

// Each reads the payload of a message of its kind. A payload that is cut
// short, has bytes left over, or holds a value out of range fails with
// kInvalidArgument.
[[nodiscard]] std::expected<LearnRound, base::core::Error> ReadLearn(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<FieldMessage, base::core::Error> ReadField(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<SampleChunk, base::core::Error> ReadSamples(
    std::span<const std::byte> payload);

}  // namespace umbra::network::protocol

UMBRA_ASSUME_NONNULL_END
