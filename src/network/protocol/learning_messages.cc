// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The encoders and the decoders of the messages of a learning phase
// (include/umbra/network/protocol/learning_messages.h). src/network/protocol/
// protocol.cc says how a message is written and read. A light sample crosses
// as its nine float32 numbers, and its decoder refuses a sample that breaks
// the rules of contract::pass::LightSample, since the coordinator node trains
// on it as it comes.

#include "umbra/network/protocol/learning_messages.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "message_wire.h"
#include "umbra/base/core/error.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/pass/learning.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "wire.h"

namespace umbra::network::protocol {
namespace {

using internal::SendWritten;
using internal::Whole;
using internal::WireReader;
using internal::WireWriter;
using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::network::transport::MessageKind;

// The least bytes of a product's index in kLearn.
constexpr std::uint64_t kProductIndexBytes = 4;

// A light sample: its position, its direction, its light, its density and
// its distance, as nine float32 numbers.
void PutLightSample(WireWriter& out,
                    const contract::pass::LightSample& sample) {
  out.Put(sample.position.x());
  out.Put(sample.position.y());
  out.Put(sample.position.z());
  out.Put(sample.direction.x());
  out.Put(sample.direction.y());
  out.Put(sample.direction.z());
  out.Put(sample.light);
  out.Put(sample.density);
  out.Put(sample.distance.Value());
}

// The light sample PutLightSample wrote. Nothing checks its rules here.
contract::pass::LightSample GetLightSample(WireReader& wire) {
  const auto across = wire.Get<float>();
  const auto upward = wire.Get<float>();
  const auto deep = wire.Get<float>();
  const auto toward_x = wire.Get<float>();
  const auto toward_y = wire.Get<float>();
  const auto toward_z = wire.Get<float>();
  const auto light = wire.Get<float>();
  const auto density = wire.Get<float>();
  const auto distance = wire.Get<float>();
  return {
      .position = base::math::Pointf<base::math::World>(across, upward, deep),
      .direction =
          base::math::Vectorf<base::math::World>(toward_x, toward_y, toward_z),
      .light = light,
      .density = density,
      .distance = base::quantity::Meters<float>(distance),
  };
}

}  // namespace

std::expected<void, Error> Send(transport::Connection& connection,
                                const LearnRound& round) {
  WireWriter out;
  out.Put(round.frame);
  out.Put(round.round);
  out.Put<std::uint64_t>(round.products.size());
  for (const base::quantity::ProductIndex product : round.products) {
    out.Put(product);
  }
  out.Put(round.images);
  return SendWritten(connection, MessageKind::kLearn, out);
}

std::vector<FieldChunk> ChunksOf(const FieldMessage& field) {
  // An empty field still goes, as one last chunk with no bytes.
  std::vector<FieldChunk> chunks;
  const std::span<const std::byte> bytes(field.bytes);
  for (std::size_t first = 0; first == 0 || first < bytes.size();
       first += kFieldChunkBytes) {
    const std::span<const std::byte> part = bytes.subspan(
        first, std::min<std::size_t>(kFieldChunkBytes, bytes.size() - first));
    chunks.push_back({
        .frame = field.frame,
        .use = field.use,
        .part = first + part.size() == bytes.size() ? ChunkPart::kLast
                                                    : ChunkPart::kMore,
        .bytes = {part.begin(), part.end()},
    });
  }
  return chunks;
}

std::expected<std::optional<FieldMessage>, Error> FieldAssembly::Add(
    FieldChunk chunk) {
  FieldMessage field = std::exchange(field_, std::nullopt)
                           .value_or(FieldMessage{
                               .frame = chunk.frame,
                               .use = chunk.use,
                               .bytes = {},
                           });
  if (field.frame != chunk.frame || field.use != chunk.use ||
      chunk.bytes.size() > kMostFieldBytes - field.bytes.size()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("a field chunk of frame {} does not continue its field, "
                    "or makes it larger than {} bytes",
                    chunk.frame, kMostFieldBytes)));
  }
  field.bytes.insert(field.bytes.end(), chunk.bytes.begin(), chunk.bytes.end());
  if (chunk.part == ChunkPart::kMore) {
    field_ = std::move(field);
    return std::nullopt;
  }
  if (field.use == FieldUse::kLearning && field.bytes.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("the field for a round of frame {} is empty",
                          field.frame)));
  }
  return field;
}

std::expected<void, Error> Send(transport::Connection& connection,
                                const FieldChunk& chunk) {
  WireWriter out;
  out.Put(chunk.frame);
  out.Put(chunk.use);
  out.Put(chunk.part);
  out.PutBytes(chunk.bytes);
  return SendWritten(connection, MessageKind::kField, out);
}

std::expected<void, Error> Send(transport::Connection& connection,
                                const SampleChunk& chunk) {
  WireWriter out;
  out.Put(chunk.frame);
  out.Put(chunk.round);
  out.PutPasses(chunk.traced);
  out.Put(chunk.part);
  out.Put<std::uint64_t>(chunk.samples.size());
  for (const contract::pass::LightSample& sample : chunk.samples) {
    PutLightSample(out, sample);
  }
  return SendWritten(connection, MessageKind::kSamples, out);
}

std::vector<SmallImageChunk> ChunksOf(const SmallImageMessage& image) {
  // An empty image still goes, as one last chunk with no floats.
  std::vector<SmallImageChunk> chunks;
  const std::span<const float> pixels(image.pixels);
  for (std::size_t first = 0; first == 0 || first < pixels.size();
       first += kSmallImageChunkFloats) {
    const std::span<const float> part = pixels.subspan(
        first,
        std::min<std::size_t>(kSmallImageChunkFloats, pixels.size() - first));
    chunks.push_back({
        .frame = image.frame,
        .round = image.round,
        .product = image.product,
        .part = first + part.size() == pixels.size() ? ChunkPart::kLast
                                                     : ChunkPart::kMore,
        .pixels = {part.begin(), part.end()},
    });
  }
  return chunks;
}

std::expected<std::optional<SmallImageMessage>, Error> SmallImageAssembly::Add(
    SmallImageChunk chunk) {
  SmallImageMessage image = std::exchange(image_, std::nullopt)
                                .value_or(SmallImageMessage{
                                    .frame = chunk.frame,
                                    .round = chunk.round,
                                    .product = chunk.product,
                                    .pixels = {},
                                });
  if (image.frame != chunk.frame || image.round != chunk.round ||
      image.product != chunk.product ||
      chunk.pixels.size() > kMostSmallImageFloats - image.pixels.size()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("a small image chunk of frame {} does not continue its "
                    "image, or makes it larger than {} floats",
                    chunk.frame, kMostSmallImageFloats)));
  }
  image.pixels.insert(image.pixels.end(), chunk.pixels.begin(),
                      chunk.pixels.end());
  if (chunk.part == ChunkPart::kMore) {
    image_ = std::move(image);
    return std::nullopt;
  }
  return image;
}

std::expected<void, Error> Send(transport::Connection& connection,
                                const SmallImageChunk& chunk) {
  WireWriter out;
  out.Put(chunk.frame);
  out.Put(chunk.round);
  out.Put(chunk.product);
  out.Put(chunk.part);
  out.Put<std::uint64_t>(chunk.pixels.size());
  for (const float value : chunk.pixels) {
    out.Put(value);
  }
  return SendWritten(connection, MessageKind::kSmallImage, out);
}

std::expected<LearnRound, Error> ReadLearn(std::span<const std::byte> payload) {
  WireReader wire(payload);
  LearnRound round;
  round.frame = wire.Get<base::quantity::FrameIndex>();
  round.round = wire.Get<contract::pass::RoundIndex>();
  const std::uint64_t products = wire.GetCount(kProductIndexBytes);
  for (std::uint64_t index = 0; index < products && !wire.HasFailed();
       ++index) {
    round.products.push_back(wire.Get<base::quantity::ProductIndex>());
  }
  round.images = wire.GetEnum(contract::pass::ImageUse::kDisplay);
  // A round traces each camera once, so each product once, and through one
  // camera at least. Two rounds at most.
  std::vector<base::quantity::ProductIndex> sorted = round.products;
  std::ranges::sort(sorted);
  if (sorted.empty() || std::ranges::adjacent_find(sorted) != sorted.end() ||
      round.round.Value() >= contract::pass::kLearningRounds.Value()) {
    wire.Fail();
  }
  return Whole(wire, std::move(round), MessageKind::kLearn);
}

std::expected<FieldChunk, Error> ReadField(std::span<const std::byte> payload) {
  WireReader wire(payload);
  FieldChunk chunk;
  chunk.frame = wire.Get<base::quantity::FrameIndex>();
  chunk.use = wire.GetEnum(FieldUse::kRendering);
  chunk.part = wire.GetEnum(ChunkPart::kLast);
  const std::span<const std::byte> bytes = wire.rest();
  if (wire.HasFailed() || bytes.size() > kFieldChunkBytes) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument, "a malformed field message"));
  }
  chunk.bytes.assign(bytes.begin(), bytes.end());
  return chunk;
}

std::expected<SampleChunk, Error> ReadSamples(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  SampleChunk chunk;
  chunk.frame = wire.Get<base::quantity::FrameIndex>();
  chunk.round = wire.Get<contract::pass::RoundIndex>();
  chunk.traced = wire.GetPasses();
  chunk.part = wire.GetEnum(ChunkPart::kLast);
  const std::uint64_t samples = wire.GetCount(kLightSampleBytes);
  chunk.samples.reserve(samples);
  for (std::uint64_t index = 0; index < samples && !wire.HasFailed(); ++index) {
    chunk.samples.push_back(GetLightSample(wire));
    if (!contract::pass::IsLightSample(chunk.samples.back())) {
      wire.Fail();
    }
  }
  if (chunk.round.Value() >= contract::pass::kLearningRounds.Value()) {
    wire.Fail();
  }
  return Whole(wire, std::move(chunk), MessageKind::kSamples);
}

std::expected<SmallImageChunk, Error> ReadSmallImage(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  SmallImageChunk chunk;
  chunk.frame = wire.Get<base::quantity::FrameIndex>();
  chunk.round = wire.Get<contract::pass::RoundIndex>();
  chunk.product = wire.Get<base::quantity::ProductIndex>();
  chunk.part = wire.GetEnum(ChunkPart::kLast);
  const std::uint64_t floats = wire.GetCount(sizeof(float));
  if (floats > kSmallImageChunkFloats ||
      chunk.round.Value() >= contract::pass::kLearningRounds.Value()) {
    wire.Fail();
  }
  chunk.pixels.reserve(wire.HasFailed() ? 0 : floats);
  for (std::uint64_t index = 0; index < floats && !wire.HasFailed(); ++index) {
    chunk.pixels.push_back(wire.Get<float>());
    if (!std::isfinite(chunk.pixels.back())) {
      wire.Fail();
    }
  }
  return Whole(wire, std::move(chunk), MessageKind::kSmallImage);
}

}  // namespace umbra::network::protocol
