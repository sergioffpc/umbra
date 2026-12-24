// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How many sample passes a device takes in its next batch. A pass is one sample
// of every pixel, and the devices take batches of passes from a shared counter
// (include/umbra/contract/pass/pass_counter.h). This file owns the size of a
// batch, the smoothed average, and the tail of a product.
//
// The problem. A batch can be too short or too long:
//
// - Each batch has costs that do not depend on its passes. A GPU is launched,
//   or the threads of a CPU device are woken, and each pixel of the film is
//   read and written once. In a short batch, these costs take most of the time.
// - A long batch keeps others waiting. At the end of a product, the other
//   devices have no pass left and wait for it. A suspend, or the film that a
//   render node has to send, waits for it at any time.
//
// The target. So a batch should last about 100 ms (kBatchTarget) on every
// device. No fixed number of passes does that: one pass takes microseconds on a
// small image and seconds on a large one. So each device measures its own time
// per pass, and divides the target by it
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md). At
// 2.5 ms per pass, a batch is 40 passes. At 3 s per pass, it is one, the least
// that a batch holds.
//
// The smoothed average. A batch may take longer for a reason that has nothing
// to do with its passes, such as another program that uses the machine for a
// moment. If the next batch followed that one time, it would be far too small.
// So the device keeps an average, and moves it only half of the way to each new
// time. From an average of 10 ms per pass, a batch at 30 ms per pass moves it
// to 20 ms. A batch at 10 ms then moves it to 15 ms. Older times fade, and one
// odd time changes little.
//
// It also bounds how fast the batches grow. Even a batch measured at no time at
// all leaves half of the average. So the target asks for at most twice as many
// passes as before. With t the newest time, a the average, and α the part of
// the way it moves, 1/2 here (kPassTimeWeight):
//
//   a ← a + α·(t − a)
//
// From product to product. The device keeps the average as a time per sample,
// one pass of one pixel, and keeps it for the whole run. The time per pass is
// that time multiplied by the pixels of the product. Say a pass of 1000 pixels
// took 10 ms, so 10 µs per sample. A product of 4000 pixels then starts at
// 40 ms per pass, and its first batch is 2 passes. Only the first batch of the
// run has no time to go by. It is one pass, and its time sets the average.
//
// The end of a product. Say 20 passes are left, and each device could render 40
// in 100 ms. The first device to come back would take all 20, and every other
// device would wait for it. So while several devices take passes, each takes at
// most its share of those left. The share follows the devices' speeds. While a
// CPU device of 10 ms per pass renders 1 pass, a GPU of 1 ms renders 10. So the
// CPU's share is 1 pass of every 11, and the GPU's is 10. Of 16 passes left,
// that is 1.45 and 14.5, rounded up to 2 and 15. With L the passes left, r the
// passes that the device renders per second, and R those of all the others
// together:
//
//   share = ⌈L·r / (r + R)⌉
//
// A device shows its time to the others after its first batch
// (include/umbra/contract/pass/takers.h). Until all of them show one, nobody
// knows the speeds, and the share is one part in 2D for D devices. Of 16 passes
// left, each of 3 devices takes at most a sixth, rounded up to 3. The next
// batches come from fewer passes left, so they shrink, down to single passes.
//
// The tail. The tail is the time at the end of a product in which devices
// without passes wait for the last batches. The product ends with its last
// pass, so one slow device can make it longer. Let 5 passes be left for the CPU
// and the GPU above. Each column is 1 ms, and a dot is a device without work:
//
//   The CPU takes one pass:            The CPU takes none:
//     cpu0  ██████████                   cpu0  ·····
//     gpu0  ████······                   gpu0  █████
//
// The CPU's one pass costs the product 5 ms. So a device takes only as many
// passes as it finishes before the other devices finish the rest, or at the
// same moment
// (docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md).
// Of 22 passes left, the CPU takes 2. They last 20 ms, and so do the other 20
// on the GPU. Of 5, it takes none, and steps aside
// (include/umbra/contract/pass/takers.h). With t the device's time per pass, b
// the passes it takes, and E(k) the time in which the others end the batches
// they render and then k more passes
// (include/umbra/contract/pass/other_devices.h):
//
//   b·t ≤ E(L − b)
//
// Two devices have no such limit. One is a device that sees no other's time,
// such as a device alone. The other is the fastest, since no device would
// render the passes that it leaves any sooner.
//
// A batch is the least of the three numbers. For the CPU above:
//
//   passes left   for 100 ms   its share   in time   the batch
//          1000           10          91        90          10
//            16           10           2         1           1
//             5           10           1         0           0
//
// The start of a product. The devices do not all reach a product at once. The
// first to come sees no other device, and would take a batch as if it were
// alone. On a small product, a slow device could take every pass. So while
// devices are still to come, a device's first batch of the product is one pass.
//
// Where the share comes from. Guided self-scheduling gives each of D processors
// 1/D of the work left. Factoring gives them half of that, so that the first to
// take, which may be slow, does not end last. umbra takes factoring's half
// until the devices show their times. After that, the share follows the speeds,
// and the limit on the tail keeps a slow device from ending last.
//
// Sources:
// - Constantine D. Polychronopoulos and David J. Kuck, "Guided Self-Scheduling:
//   A Practical Scheduling Scheme for Parallel Supercomputers", IEEE
//   Transactions on Computers C-36(12), 1987, doi:10.1109/TC.1987.5009495; the
//   share of 1/D of what is left.
// - Susan Flynn Hummel, Edith Schonberg and Lawrence E. Flynn, "Factoring: A
//   Method for Scheduling Parallel Loops", Communications of the ACM 35(8),
//   1992, doi:10.1145/135226.135232; half of that share.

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

// α: the part of the way that a device's smoothed time per sample moves to the
// time of its newest batch, from 0 to 1.
inline constexpr double kPassTimeWeight = 0.5;

// What a device knows of the passes left and of the other devices when it sizes
// a batch.
struct SharedPasses {
  // The passes at hand: those left of the product, or those the feed holds.
  // 0 when the feed holds none yet, and the device is to wait for some.
  base::quantity::PassCount left;
  // The devices taking passes of the product now, this one included.
  base::quantity::DeviceCount devices{1};
  // The devices taking passes of the product now, this one excluded.
  OtherDevices others;
};

// The size of one device's batches, over the whole run. The device says how
// many pixels each product has, asks for a size before each batch, and tells
// the time of each rendered batch. BatchSize reads no clock: whoever renders
// the batches measures them.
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

  // Says that the device starts to take batches of a product, or comes back to
  // one. Until its next batch is rendered, the device may be ahead of the
  // others (Company). PassCounter::ForEachBatch calls it as it starts.
  void Begin() { product_ = Product::kStarting; }

  // The time per pass of the product, at the smoothed time per sample. None
  // before the first batch of the run.
  [[nodiscard]] std::optional<std::chrono::duration<double>> PassTime() const {
    if (!sample_time_.has_value()) {
      return std::nullopt;
    }
    return *sample_time_ * static_cast<double>(pixels_.Value());
  }

  // The passes of the next batch, given `shared`: the least of the three
  // numbers of the file description, and at most the samples that a film
  // counts. It is one pass for the first batch of the run, and for the first of
  // a product that other devices are still to join. It may be none: the device
  // then leaves the passes to the others. The counter or the feed cuts the
  // batch at the passes it has at hand.
  [[nodiscard]] base::quantity::PassCount Next(
      const SharedPasses& shared) const {
    if (fixed_.has_value()) {
      return *fixed_;
    }
    const std::optional<std::chrono::duration<double>> pass_time = PassTime();
    // A device that starts a product before the others have joined takes one
    // pass, as in the first batch of the run. It cannot tell how fast the
    // devices to come will render the rest, and a larger batch could end after
    // them.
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

  // The share of a device of `pass_time` in the passes left of `shared`,
  // rounded up, at least 1. It follows the devices' speeds once every device
  // that takes shows a time. Before, it is one part in 2D, for D devices. A
  // device alone has no limit, since no other device waits for it. Nor is there
  // one before any pass is at hand.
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

  // L·r/(r + R), rounded up, at least 1: the part of the L passes left that
  // goes to the device, by its speed r = 1/t beside the others' speeds R, added
  // up. The code has times rather than speeds. T = 1/R is the time that the
  // others together take per pass, and the part is L·T/(T + t). A part that
  // ends within a thousandth of a pass above a whole number rounds down, since
  // the excess is a rounding error.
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

  // The most passes b of `shared` that a device of `pass_time` finishes no
  // later than the others finish the other L − b passes. It may be 0. The
  // fastest device has no limit. Nor is there one before any pass is at hand.
  //
  // With one more pass, the device ends later, and the others have one pass
  // less, so they end no later than before. So if b passes are late, more
  // passes are late too. A bisection finds the largest b in time: it halves the
  // range where that b may lie until one number is left.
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
