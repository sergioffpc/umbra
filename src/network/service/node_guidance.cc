// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How NodeGuidance (src/network/service/node_guidance.h) turns the
// coordinator node's messages into steps, and the devices' samples into
// kSamples messages.

#include "node_guidance.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "outbox.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/pass/learning.h"
#include "umbra/network/protocol/learning_messages.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"

namespace umbra::network::service {
namespace {

using Kind = contract::pass::GuidanceStep::Kind;

// The most light samples that one kSamples carries.
constexpr std::size_t kSamplesPerChunk =
    protocol::kSampleChunkBytes / protocol::kLightSampleBytes;

}  // namespace

void NodeGuidance::Announce(protocol::FrameGuiding guiding) {
  const std::scoped_lock lock(mutex_);
  if (guiding == protocol::FrameGuiding::kUnguided) {
    Add({
        .kind = Kind::kRender,
        .round = {},
        .products = {},
        .field = {},
        .images = {},
    });
  }
}

void NodeGuidance::Learn(const protocol::LearnRound& round) {
  const std::scoped_lock lock(mutex_);
  Add({
      .kind = Kind::kTrace,
      .round = round.round,
      .products = round.products,
      .field = learning_field_,
      .images = round.images,
  });
}

void NodeGuidance::Field(protocol::FieldMessage field) {
  const std::scoped_lock lock(mutex_);
  std::optional<std::size_t> kept;
  if (!field.bytes.empty()) {
    fields_.push_back(std::move(field.bytes));
    kept = fields_.size() - 1;
  }
  if (field.use == protocol::FieldUse::kLearning) {
    learning_field_ = kept;
    return;
  }
  Add({
      .kind = Kind::kRender,
      .round = {},
      .products = {},
      .field = kept,
      .images = {},
  });
}

contract::pass::GuidanceStep NodeGuidance::Await(
    contract::pass::StepCount done) {
  const std::scoped_lock lock(mutex_);
  const std::size_t next = done.Value() + 1;
  while (steps_.size() < next &&
         (steps_.empty() || steps_.back().kind == Kind::kTrace)) {
    added_.wait(mutex_);
  }
  return StepAt(std::min(next, steps_.size()));
}

void NodeGuidance::Send(contract::pass::RoundIndex round,
                        std::vector<contract::pass::LightSample> samples,
                        base::quantity::PassCount traced) {
  std::span<const contract::pass::LightSample> rest(samples);
  // Samples that found no light still make one chunk, with no sample: each
  // chunk tells the coordinator node that the round moves.
  const std::size_t chunks = std::max<std::size_t>(
      1, (samples.size() + kSamplesPerChunk - 1) / kSamplesPerChunk);
  for (std::size_t sent = 0; sent < chunks; ++sent) {
    const std::span<const contract::pass::LightSample> part =
        rest.first(std::min(kSamplesPerChunk, rest.size()));
    rest = rest.subspan(part.size());
    outbox_->Post([chunk = protocol::SampleChunk{
                       .frame = frame_,
                       .round = round,
                       .traced = traced,
                       .part = protocol::ChunkPart::kMore,
                       .samples = {part.begin(), part.end()},
                   }](transport::Connection& connection) {
      return protocol::Send(connection, chunk);
    });
  }
}

void NodeGuidance::Show(contract::pass::RoundIndex round,
                        base::quantity::ProductIndex product,
                        std::vector<float> pixels) {
  for (protocol::SmallImageChunk& chunk : protocol::ChunksOf({
           .frame = frame_,
           .round = round,
           .product = product,
           .pixels = std::move(pixels),
       })) {
    outbox_->Post(
        [chunk = std::move(chunk)](transport::Connection& connection) {
          return protocol::Send(connection, chunk);
        });
  }
}

void NodeGuidance::Traced(contract::pass::RoundIndex round,
                          base::quantity::PassCount passes) {
  UMBRA_LOG_DEBUG(kCluster, "frame {}: round {} traced, {} passes", frame_,
                  round, passes);
  outbox_->Post([chunk = protocol::SampleChunk{
                     .frame = frame_,
                     .round = round,
                     .traced = passes,
                     .part = protocol::ChunkPart::kLast,
                     .samples = {},
                 }](transport::Connection& connection) {
    return protocol::Send(connection, chunk);
  });
}

void NodeGuidance::Stop() {
  const std::scoped_lock lock(mutex_);
  Add({
      .kind = Kind::kStop,
      .round = {},
      .products = {},
      .field = {},
      .images = {},
  });
}

void NodeGuidance::Add(Step step) {
  if (!steps_.empty() && steps_.back().kind != Kind::kTrace) {
    return;
  }
  steps_.push_back(std::move(step));
  added_.notify_all();
}

contract::pass::GuidanceStep NodeGuidance::StepAt(std::size_t number) const {
  const Step& step = steps_.at(number - 1);
  return {
      .kind = step.kind,
      .number = contract::pass::StepCount(static_cast<std::uint32_t>(number)),
      .round = step.round,
      .products = step.products,
      .field = step.field.has_value()
                   ? std::span<const std::byte>(fields_.at(*step.field))
                   : std::span<const std::byte>(),
      .images = step.images,
  };
}

}  // namespace umbra::network::service
