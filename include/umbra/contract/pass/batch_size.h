// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How many sample passes a device takes in its next batch. This file owns
// the rule. See include/umbra/contract/pass/pass_counter.h for sample passes
// and the counter that hands out batches.
//
// The target. A batch should last about as long on every device, whatever
// the device, the image and the scene:
//
// - Too short a batch wastes its fixed costs. These are a launch of the GPU,
//   the wake of a CPU device's threads, and one read and one write of the
//   film per pixel.
// - Too long a batch keeps the other devices waiting at the end of the
//   product. A suspend or a partial film waits for it at any time.
//
// A number of passes cannot say how long a batch lasts. One pass takes
// microseconds on a small image and seconds on a large one. So the device's
// own time per pass sizes the batch: a batch is kBatchTarget divided by that
// time (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
//
// The smoothed time. Something other than its passes may slow a batch, such
// as a copy of the film or another process. So an exponential moving
// average smooths the time per pass. With t the time per pass of the newest
// batch, in seconds, and α its weight, the average a becomes
//
//   a ← a + α·(t − a)
//
// The first batch sets a. A device knows nothing of a product before it
// renders some of it, so its first batch is one pass. At α = 1/2, the
// average keeps at least half of its value. So batches grow at most twofold
// at a time. One batch measured too fast cannot make the next one last many
// times the target.
//
// The end of a product. Near the end, the target alone is too much. Say the
// passes left are fewer than what the devices render in 100 ms. Then the
// first device to come back would take them all, and the others would wait
// for it. So while several devices share the passes, none takes more than a
// share of those left. The share is one part in 2D, for D devices. Batches
// then shrink as the passes run out, down to single passes. The devices end
// close together, whatever their speeds, which the share ignores.
//
// Guided self-scheduling gives each processor 1/D of the iterations left
// (Polychronopoulos and Kuck). Factoring gives half of that (Hummel,
// Schonberg and Flynn). Half keeps the first takers from ending last, when
// they are the slow ones.
//
// Sources:
//
// - Polychronopoulos and Kuck, "Guided Self-Scheduling: A Practical
//   Scheduling Scheme for Parallel Supercomputers", IEEE Transactions on
//   Computers, 1987.
// - Hummel, Schonberg and Flynn, "Factoring: A Method for Scheduling
//   Parallel Loops", Communications of the ACM, 1992.

#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// How long a batch should last, on every device.
inline constexpr std::chrono::duration<double> kBatchTarget =
    std::chrono::milliseconds(100);

// α: the weight of a device's newest batch in its smoothed time per pass,
// from 0 to 1.
inline constexpr double kPassTimeWeight = 0.5;

// What a device shares when it sizes a batch.
struct SharedPasses {
  // The passes at hand: those left of the product, or those the feed holds.
  // 0 when the feed holds none yet, and the device is to wait for some.
  base::quantity::PassCount left;
  // The devices taking passes of the product now, this one included.
  base::quantity::DeviceCount devices{1};
};

// The size of one device's batches of one product. The device asks it
// before each batch, and tells it the time of each rendered batch. It reads
// no clock: whoever renders the batches measures them.
class BatchSize {
 public:
  // Batches of about kBatchTarget each, after a first one of one pass.
  BatchSize() = default;

  // Batches of `passes` passes, at least 1, whatever time they take. A test
  // uses it, since a test must not depend on how fast its machine runs. A
  // benchmark uses it as a baseline to compare with.
  [[nodiscard]] static BatchSize Fixed(base::quantity::PassCount passes) {
    BatchSize size;
    size.fixed_ = std::max(passes, base::quantity::PassCount(1));
    return size;
  }

  // The passes of the next batch, out of `shared`. At least 1, and at most
  // the most a film counts. When other devices take from `shared` too, at
  // most the device's share. The counter or the feed then cuts the batch at
  // the passes it has at hand.
  [[nodiscard]] base::quantity::PassCount Next(SharedPasses shared) const {
    if (fixed_.has_value()) {
      return *fixed_;
    }
    return std::min(ForTheTarget(), ShareOf(shared));
  }

  // Folds into the smoothed time per pass the `time` that a batch of
  // `passes` passes took. `passes` is at least 1.
  void Rendered(base::quantity::PassCount passes,
                std::chrono::duration<double> time) {
    const std::chrono::duration<double> newest = time / passes.Value();
    if (!pass_time_.has_value()) {
      pass_time_ = newest;
      return;
    }
    *pass_time_ += kPassTimeWeight * (newest - *pass_time_);
  }

 private:
  // The most passes a device takes of `shared`: one part in 2D of those
  // left, rounded up, for D devices. No limit for a device alone, which no
  // other device waits for. No limit either before any pass is at hand.
  [[nodiscard]] static base::quantity::PassCount ShareOf(SharedPasses shared) {
    if (shared.devices <= base::quantity::DeviceCount(1) ||
        shared.left == base::quantity::PassCount()) {
      return base::quantity::PassesOf(film::kMostSamplesCounted);
    }
    const std::uint64_t parts = std::uint64_t{2} * shared.devices.Value();
    return base::quantity::PassCount(
        static_cast<std::uint32_t>((shared.left.Value() + parts - 1) / parts));
  }

  // The passes that last kBatchTarget at the smoothed time per pass. 1
  // before the first batch.
  [[nodiscard]] base::quantity::PassCount ForTheTarget() const {
    if (!pass_time_.has_value()) {
      return base::quantity::PassCount(1);
    }
    // The most passes a batch holds: as many as a film counts samples.
    const base::quantity::PassCount most =
        base::quantity::PassesOf(film::kMostSamplesCounted);
    // Compares before it divides. A time of zero, from a clock too coarse
    // for the batch, asks for the most.
    if (*pass_time_ * most.Value() <= kBatchTarget) {
      return most;
    }
    return base::quantity::PassCount(
        std::max(static_cast<std::uint32_t>(kBatchTarget / *pass_time_), 1U));
  }

  // The size of every batch, when it is fixed.
  std::optional<base::quantity::PassCount> fixed_;
  // The smoothed time per pass. None before the first batch.
  std::optional<std::chrono::duration<double>> pass_time_;
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
