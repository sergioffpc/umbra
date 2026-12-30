// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a render node's devices do in a frame's learning phase, as the
// coordinator node's messages say (include/umbra/contract/pass/learning.h
// explains the phase). NodeGuidance is the render node's
// contract::pass::FrameGuidance of one frame.
//
// The problem. The devices of a render node ask what to do once they have
// committed a frame, on their own threads. The coordinator node says it in
// messages, which the render node's receiving thread reads, at any time:
//
// - kFrame says whether the frame is guided. A render node syncs a frame
//   ahead, so its devices may ask before kFrame has come.
// - kLearn asks the coordinator node's own render node to trace a round.
// - kField brings a field: for the next round, or for the render.
//
// The solution. NodeGuidance keeps the steps that the messages give, in
// order, and each device's thread asks for the step after the last one it
// took:
//
//   kFrame, unguided                 ─▶ render, with no field
//   kField for the render            ─▶ render, with that field
//   kLearn                           ─▶ trace the round, with the last field
//                                       for a round, or none in round 0
//   the render node leaves or stops  ─▶ stop
//
// A device that asks before the next step has come waits. The light samples
// that the devices send go out through the render node's outbox, in chunks
// of at most protocol::kSampleChunkBytes, so that a heartbeat waits little
// behind them. So do the small images of a round for a display, in chunks
// of at most protocol::kSmallImageChunkFloats.

#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <optional>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/network/protocol/learning_messages.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/service/outbox.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::service {

// The guidance of one frame of a render node (see the file's description).
// It is thread-safe.
class NodeGuidance final : public contract::pass::FrameGuidance {
 public:
  // The guidance of `frame`, whose samples go out through `outbox`, which
  // outlives it.
  NodeGuidance(base::quantity::FrameIndex frame,
               Outbox& outbox UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : frame_(frame), outbox_(&outbox) {}

  // Takes what kFrame says of the frame. An unguided frame renders at once,
  // with no field.
  void Announce(protocol::FrameGuiding guiding) UMBRA_EXCLUDES(mutex_);

  // Takes `round`, a kLearn of the frame: the devices trace it next.
  void Learn(const protocol::LearnRound& round) UMBRA_EXCLUDES(mutex_);

  // Takes `field`, a kField of the frame: the field of the next round, or
  // that of the render.
  void Field(protocol::FieldMessage field) UMBRA_EXCLUDES(mutex_);

  [[nodiscard]] contract::pass::GuidanceStep Await(
      contract::pass::StepCount done) override UMBRA_EXCLUDES(mutex_);
  void Send(contract::pass::RoundIndex round,
            std::vector<contract::pass::LightSample> samples,
            base::quantity::PassCount traced) override;
  void Show(contract::pass::RoundIndex round,
            base::quantity::ProductIndex product,
            std::vector<float> pixels) override;
  void Traced(contract::pass::RoundIndex round,
              base::quantity::PassCount passes) override;
  void Stop() override UMBRA_EXCLUDES(mutex_);

 private:
  // A step, as the messages gave it. Its field is an index into fields_, or
  // none.
  struct Step {
    contract::pass::GuidanceStep::Kind kind =
        contract::pass::GuidanceStep::Kind::kStop;
    contract::pass::RoundIndex round;
    std::vector<base::quantity::ProductIndex> products;
    std::optional<std::size_t> field;
    contract::pass::ImageUse images = contract::pass::ImageUse::kNone;
  };

  // Adds `step`, and wakes the devices that wait. Nothing is added after a
  // step that renders or stops.
  void Add(Step step) UMBRA_REQUIRES(mutex_);
  // The step numbered `number`, from 1, as the devices take it.
  [[nodiscard]] contract::pass::GuidanceStep StepAt(std::size_t number) const
      UMBRA_REQUIRES(mutex_);

  // The frame.
  base::quantity::FrameIndex frame_;
  // Where the samples go.
  Outbox* outbox_;
  // Guards everything below.
  mutable std::mutex mutex_;
  // Woken as a step is added.
  std::condition_variable_any added_;
  // The steps, in order.
  std::vector<Step> steps_ UMBRA_GUARDED_BY(mutex_);
  // The fields that came, in order. A deque keeps each where it is, so the
  // spans that the steps give stay valid.
  std::deque<std::vector<std::byte>> fields_ UMBRA_GUARDED_BY(mutex_);
  // The last field for a round, or none before one comes.
  std::optional<std::size_t> learning_field_ UMBRA_GUARDED_BY(mutex_);
};

}  // namespace umbra::network::service

UMBRA_ASSUME_NONNULL_END
