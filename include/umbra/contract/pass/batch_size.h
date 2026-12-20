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
// average smooths the time. With t the time per sample of the newest batch,
// in seconds, and α its weight, the average a becomes
//
//   a ← a + α·(t − a)
//
// A sample is one pass of one pixel. A device keeps a for the whole run,
// from one product to the next and from one frame to the next. A product's
// time per pass is a times its pixels. So a product of another resolution
// starts from what the device measured before. The first batch of the run
// sets a. The device knows nothing before it renders, so that batch is one
// pass. At α = 1/2, the average keeps at least half of its value. So
// batches grow at most twofold at a time. One batch measured too fast
// cannot make the next one last many times the target.
//
// The end of a product. Near the end, the target alone is too much. Say the
// passes left are fewer than what the devices render in 100 ms. Then the
// first device to come back would take them all, and the others would wait
// for it. So while several devices share the passes, none takes more than a
// share of those left. The share follows the device's rate r = 1/t beside
// the others' summed rate R:
//
//   share = ⌈L·r / (r + R)⌉
//
// L is the passes left. Two devices of one speed take half each, and a GPU
// beside a much slower CPU takes nearly all. Until every device that takes
// shows a time, the share is one part in 2D, for D devices. Batches then
// shrink as the passes run out, down to single passes.
//
// The tail. A product ends with its last pass. So the slowest device's last
// batch sets the product's time, and the faster devices wait for it. A
// device of time per pass t takes b passes only if it finishes them before
// the other devices finish the rest
// (docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md):
//
//   b·t ≤ E(L − b)
//
// E(k) is the time the others need for k passes, in whole passes
// (include/umbra/contract/pass/other_devices.h). Near the end, the others
// cannot split the few passes left finer than one each. So E(k) is at
// least the fastest other's pass, where a rate would see them done sooner.
// A device alone has no such limit. Nor has the fastest device: no device
// would take the passes it leaves sooner. When the limit gives no pass, the
// device takes none. It leaves the passes to the others
// (include/umbra/contract/pass/takers.h).
//
// A device that starts a product before every device it expects has
// joined cannot tell how fast the rest will go. So its first batch of the
// product is one pass, as a blind batch is. Then the others have joined,
// and the limit applies.
//
// Guided self-scheduling gives each processor 1/D of the iterations left
// (Polychronopoulos and Kuck). Factoring gives half of that (Hummel,
// Schonberg and Flynn). Half keeps the first takers from ending last, when
// they are the slow ones. Once every device shows a time, the share weighs
// each device by its rate instead, and the tail limit keeps a slow device
// from ending last.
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
#include <cmath>
#include <cstdint>
#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/pass/other_devices.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// How long a batch should last, on every device.
inline constexpr std::chrono::duration<double> kBatchTarget =
    std::chrono::milliseconds(100);

// α: the weight of a device's newest batch in its smoothed time per sample,
// from 0 to 1.
inline constexpr double kPassTimeWeight = 0.5;

// What a device shares when it sizes a batch.
struct SharedPasses {
  // The passes at hand: those left of the product, or those the feed holds.
  // 0 when the feed holds none yet, and the device is to wait for some.
  base::quantity::PassCount left;
  // The devices taking passes of the product now, this one included.
  base::quantity::DeviceCount devices{1};
  // The devices taking passes of the product now, this one excluded.
  OtherDevices others;
};

// The size of one device's batches, over the whole run. The device tells
// it each product's pixels, asks it before each batch, and tells it the
// time of each rendered batch. It reads no clock: whoever renders the
// batches measures them.
class BatchSize {
 public:
  // Batches of about kBatchTarget each, after a first one of one pass.
  BatchSize() = default;

  // Batches of `passes` passes, at least 1, whatever time they take. A test
  // uses it, since a test must not depend on how fast its machine runs. A
  // benchmark uses it as a baseline to compare with. It still times the
  // batches, for the other devices to see (PassTime).
  [[nodiscard]] static BatchSize Fixed(base::quantity::PassCount passes) {
    BatchSize size;
    size.fixed_ = std::max(passes, base::quantity::PassCount(1));
    return size;
  }

  // Sizes the batches of a product of `pixels` pixels from now on, at least
  // 1. The device calls it as each product starts.
  void ForProduct(base::quantity::PixelCount pixels) {
    pixels_ = std::max(pixels, base::quantity::PixelCount(1));
  }

  // Starts the device's batches of a product, or its return to one. Until
  // its next batch, the device may be ahead of the others (Company).
  // PassCounter::ForEachBatch calls it as it starts.
  void Begin() { product_ = Product::kStarting; }

  // The time per pass of the product, at the smoothed time per sample. None
  // before the first batch of the run.
  [[nodiscard]] std::optional<std::chrono::duration<double>> PassTime() const {
    if (!sample_time_.has_value()) {
      return std::nullopt;
    }
    return *sample_time_ * static_cast<double>(pixels_.Value());
  }

  // The passes of the next batch, out of `shared`, at most the most a film
  // counts. The first batch of the run is one pass. When other devices take
  // from `shared` too, at most the device's share, and no more than it
  // finishes before the others finish the rest. That may be none: the
  // device then leaves the passes to the others. The counter or the feed
  // cuts the batch at the passes it has at hand.
  [[nodiscard]] base::quantity::PassCount Next(
      const SharedPasses& shared) const {
    if (fixed_.has_value()) {
      return *fixed_;
    }
    const std::optional<std::chrono::duration<double>> pass_time = PassTime();
    // A device that starts a product before the others have joined takes
    // one pass, as it would blind. It cannot tell how fast the devices to
    // come take the rest, and a larger batch could end after them.
    if (!pass_time.has_value() ||
        (product_ == Product::kStarting &&
         shared.others.company() == Company::kToCome)) {
      return base::quantity::PassCount(1);
    }
    return std::min({
        ForTheTarget(*pass_time),
        ShareOf(shared, *pass_time),
        InTime(shared, *pass_time),
    });
  }

  // Folds into the smoothed time per sample the `time` that a batch of
  // `passes` passes of the product took. `passes` is at least 1.
  void Rendered(base::quantity::PassCount passes,
                std::chrono::duration<double> time) {
    const std::chrono::duration<double> newest =
        time / (static_cast<double>(passes.Value()) *
                static_cast<double>(pixels_.Value()));
    product_ = Product::kStarted;
    if (!sample_time_.has_value()) {
      sample_time_ = newest;
      return;
    }
    *sample_time_ += kPassTimeWeight * (newest - *sample_time_);
  }

 private:
  // The most passes a batch holds: as many as a film counts samples.
  [[nodiscard]] static constexpr base::quantity::PassCount Most() {
    return base::quantity::PassesOf(film::kMostSamplesCounted);
  }

  // The most passes a device of `pass_time` takes of `shared`: its part of
  // those left by its rate, rounded up, at least 1. Until every device that
  // takes shows a time, one part in 2D instead, for D devices. No limit for
  // a device alone, which no other device waits for. No limit either before
  // any pass is at hand.
  [[nodiscard]] static base::quantity::PassCount ShareOf(
      const SharedPasses& shared, std::chrono::duration<double> pass_time) {
    if (shared.devices <= base::quantity::DeviceCount(1) ||
        shared.left == base::quantity::PassCount()) {
      return Most();
    }
    if (shared.others.timed() + base::quantity::DeviceCount(1) ==
        shared.devices) {
      return ByRate(shared, pass_time);
    }
    const std::uint64_t parts = std::uint64_t{2} * shared.devices.Value();
    return base::quantity::PassCount(
        static_cast<std::uint32_t>((shared.left.Value() + parts - 1) / parts));
  }

  // L·r/(r + R), rounded up, at least 1: the part of the L passes left at
  // the device's rate r = 1/t, beside the others' summed rate R. With
  // T = 1/R, that is L·T/(T + t). A part that ends just past a whole pass,
  // by a thousandth of one, rounds down.
  [[nodiscard]] static base::quantity::PassCount ByRate(
      const SharedPasses& shared, std::chrono::duration<double> pass_time) {
    const std::chrono::duration<double> together =
        shared.others.PassTimeTogether();
    const double part = static_cast<double>(shared.left.Value()) *
                        (together / (together + pass_time));
    constexpr double kRounding = 1e-3;
    return base::quantity::PassCount(
        std::max(static_cast<std::uint32_t>(std::ceil(part - kRounding)), 1U));
  }

  // The passes that last kBatchTarget at `pass_time`, at least 1.
  [[nodiscard]] static base::quantity::PassCount ForTheTarget(
      std::chrono::duration<double> pass_time) {
    // Compares before it divides. A time of zero, from a clock too coarse
    // for the batch, asks for the most.
    if (pass_time * Most().Value() <= kBatchTarget) {
      return Most();
    }
    return base::quantity::PassCount(
        std::max(static_cast<std::uint32_t>(kBatchTarget / pass_time), 1U));
  }

  // The most passes b of `shared` that a device of `pass_time` finishes
  // before the others finish the other L − b passes, which may be 0. No
  // limit for the fastest device, nor before any pass is at hand.
  //
  // The others finish the rest later as b grows, and the device later
  // still. So b passes are in time up to some b, and not past it. A
  // bisection finds that b.
  [[nodiscard]] static base::quantity::PassCount InTime(
      const SharedPasses& shared, std::chrono::duration<double> pass_time) {
    const OtherDevices& others = shared.others;
    if (shared.left == base::quantity::PassCount() ||
        others.timed() == base::quantity::DeviceCount() ||
        pass_time <= others.Fastest()) {
      return Most();
    }
    const std::uint32_t left = shared.left.Value();
    // No pass is always in time. The bisection keeps `in_time` in time, and
    // `late` and every b above it late.
    std::uint32_t in_time = 0;
    std::uint32_t late = left + 1;
    while (late - in_time > 1) {
      const std::uint32_t passes = in_time + ((late - in_time) / 2);
      if (others.CanFinishBefore(base::quantity::PassCount(left - passes),
                                 pass_time * static_cast<double>(passes))) {
        late = passes;
      } else {
        in_time = passes;
      }
    }
    return base::quantity::PassCount(in_time);
  }

  // The size of every batch, when it is fixed.
  std::optional<base::quantity::PassCount> fixed_;
  // The pixels of the product the device renders.
  base::quantity::PixelCount pixels_{1};
  // The smoothed time per sample: one pass of one pixel. None before the
  // first batch of the run.
  std::optional<std::chrono::duration<double>> sample_time_;
  // Whether the device has rendered a batch since Begin.
  enum class Product : std::uint8_t {
    kStarting,
    kStarted,
  };
  Product product_ = Product::kStarting;
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
