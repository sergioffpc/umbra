// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How many sample passes a device takes in its next batch. This file owns the
// rule; see include/umbra/device/pass_counter.h for sample passes and the
// counter batches are taken from.
//
// A batch should last about as long on every device, whatever the device, the
// image and the scene. Too short a batch wastes its fixed costs: a launch of
// the GPU, the wake of a CPU device's threads, one read and one write of the
// film per pixel. Too long a batch keeps the other devices waiting for it at
// the end of the product, and a suspend or a partial film waiting for it at
// any time. A number of passes cannot say how long a batch lasts, since one
// pass takes microseconds on a small image and seconds on a large one, so the
// device's own time per pass does: a batch is kBatchTarget over it
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
//
// The time per pass is smoothed by an exponential moving average, since a
// batch may be slowed by what is not its passes, as a copy of the film or
// another process. With t the time per pass of the newest batch and α its
// weight, the average a becomes a + α·(t − a); the first batch sets it. A
// device knows nothing of a product before it renders some of it, so its
// first batch is one pass. At α = 1/2 the average at least keeps half of its
// value, so batches grow at most twofold at a time: one batch measured too
// fast cannot make the next one last many times the target.

#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>

#include "umbra/core/safety.h"
#include "umbra/device/film_layout.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// How long a batch should last, on every device.
inline constexpr std::chrono::duration<double> kBatchTarget =
    std::chrono::milliseconds(100);

// α: the weight of a device's newest batch in its smoothed time per pass,
// from 0 to 1.
inline constexpr double kPassTimeWeight = 0.5;

// The size of one device's batches of one product: asked before each batch,
// told the time of each once rendered. It reads no clock: whoever renders
// the batches measures them.
class BatchSize {
 public:
  // Batches of about kBatchTarget each, after a first one of one pass.
  BatchSize() = default;

  // Batches of `passes` passes, at least 1, whatever time they take: for a
  // test, which must not depend on how fast its machine runs, and for a
  // benchmark to compare with.
  [[nodiscard]] static BatchSize Fixed(std::uint32_t passes) {
    BatchSize size;
    size.fixed_ = std::max(passes, 1U);
    return size;
  }

  // The passes of the next batch: at least 1, and at most the most a film
  // counts. The counter or the feed it is taken from cuts it at the passes
  // it has at hand.
  [[nodiscard]] std::uint32_t Next() const {
    if (fixed_.has_value()) {
      return *fixed_;
    }
    if (!pass_time_.has_value()) {
      return 1;
    }
    // Compared before it divides: a time of zero, from a clock too coarse
    // for the batch, asks for the most.
    if (*pass_time_ * kMostSamplesCounted <= kBatchTarget) {
      return kMostSamplesCounted;
    }
    return std::max(static_cast<std::uint32_t>(kBatchTarget / *pass_time_), 1U);
  }

  // Takes the `time` a batch of `passes` passes, at least 1, took into the
  // smoothed time per pass.
  void Rendered(std::uint32_t passes, std::chrono::duration<double> time) {
    const std::chrono::duration<double> newest = time / passes;
    if (!pass_time_.has_value()) {
      pass_time_ = newest;
      return;
    }
    *pass_time_ += kPassTimeWeight * (newest - *pass_time_);
  }

 private:
  // The size of every batch, when it is fixed.
  std::optional<std::uint32_t> fixed_;
  // The smoothed time per pass; none before the first batch.
  std::optional<std::chrono::duration<double>> pass_time_;
};

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END
