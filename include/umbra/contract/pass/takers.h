// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The devices that take a product's passes now, and the time each takes
// for a pass. A device sizes its batch from the others' times
// (include/umbra/contract/pass/batch_size.h): a slower device leaves the
// product's last passes to the faster ones
// (docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md).
//
// Each device that renders the product holds a Taker while it takes. The
// Taker holds a seat, where the device publishes its time per pass after
// each batch. The other devices read the seats before each of their
// batches. The seats are atomics, so nothing locks: a device reads a time a
// batch old at worst, which sizes one batch a little off.
//
// A device that refuses the passes left steps aside. It no longer counts
// among the devices that take, nor among the others' times. The last device
// that takes never steps aside. So some device always takes the passes left,
// whatever the times the devices read.

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/other_devices.h"
#include "umbra/contract/pass/pass_feed.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// The devices that take a product's passes now. One PassCounter holds one.
// Thread-safe, and lock-free.
class Takers {
 public:
  Takers() = default;
  Takers(const Takers&) = delete;
  Takers& operator=(const Takers&) = delete;
  Takers(Takers&&) = delete;
  Takers& operator=(Takers&&) = delete;
  ~Takers() = default;

  // Says that `devices` devices take the product's passes, unless some sit
  // out. Called once, before any device joins. A device that starts the
  // product while others are still to come sizes its first batch for that.
  void Expect(base::quantity::DeviceCount devices) {
    expected_.store(devices.Value(), std::memory_order_relaxed);
  }

  // The devices that take now: those that joined, and have neither left nor
  // stepped aside. It may change as it is read.
  [[nodiscard]] base::quantity::DeviceCount count() const {
    return base::quantity::DeviceCount(count_.load(std::memory_order_relaxed));
  }

 private:
  friend class Taker;

  // Each seat's time per pass, in seconds. 0 marks a seat no device holds,
  // and a negative time one whose device shows no time. A seat starts free.
  // The seats hold a raw double because no duration is an atomic the
  // standard makes lock-free. Taker converts at its boundary. Relaxed: a
  // time sizes a batch, and publishes no data.
  std::array<std::atomic<double>, kMostTimedTakers.Value()> seats_{};
  // When each seat's device ends the batch it renders, as ticks of
  // std::chrono::steady_clock. 0 when it renders none, or none it timed.
  // Raw ticks for the same reason as the seats.
  std::array<std::atomic<std::int64_t>, kMostTimedTakers.Value()> ends_{};
  // See count(), as the raw number an atomic adds to. Relaxed: a step aside
  // reads and writes it in one read-modify-write. So two devices never both
  // see themselves as the last.
  std::atomic<std::uint32_t> count_{0};
  // The devices Expect says, and those that ever joined, as raw numbers an
  // atomic adds to. Relaxed: they size a batch, and publish no data.
  std::atomic<std::uint32_t> expected_{0};
  std::atomic<std::uint32_t> joined_{0};
};

// What a device's step aside did. See Taker::StepAside.
enum class Aside : std::uint8_t {
  // The device stepped aside. Another device still takes.
  kSteppedAside,
  // The device is the last that takes, and stays.
  kLast,
};

// One device among a product's Takers, from its construction to its
// destruction. It runs on the device's thread.
class Taker {
 public:
  // Joins `takers` with `pass_time`, the device's time per pass, if it has
  // one. As it leaves or steps aside, it wakes the devices that wait on
  // `feed`, if any (PassFeed::OnTakersChanged): the passes they refused may
  // now be theirs. `feed` outlives the Taker.
  Taker(Takers& takers UMBRA_LIFETIME_CAPTURE_BY_THIS,
        std::optional<std::chrono::duration<double>> pass_time,
        PassFeed* UMBRA_NULLABLE feed = nullptr);
  Taker(const Taker&) = delete;
  Taker& operator=(const Taker&) = delete;
  Taker(Taker&&) = delete;
  Taker& operator=(Taker&&) = delete;
  // Leaves the takers, then wakes the devices that wait on the feed.
  ~Taker();

  // Shows the other devices that the device renders `passes` passes from
  // `start`, at `pass_time` each. Nothing when it has no time yet.
  void Renders(std::chrono::steady_clock::time_point start,
               base::quantity::PassCount passes,
               std::optional<std::chrono::duration<double>> pass_time);

  // Shows `pass_time` to the other devices, while the device takes, and
  // that it renders no batch.
  void Publish(std::optional<std::chrono::duration<double>> pass_time);

  // The other devices that take now, as they timed themselves, and how long
  // each still renders its batch.
  [[nodiscard]] OtherDevices Others() const;

  // Stops counting the device among those that take, unless it is the last.
  // The device then takes no pass until StepBack.
  [[nodiscard]] Aside StepAside();

  // Counts the device again among those that take, with `pass_time`, after
  // a StepAside that stepped aside.
  void StepBack(std::optional<std::chrono::duration<double>> pass_time);

 private:
  // Whether the device counts among those that take.
  enum class State : std::uint8_t {
    kTaking,
    kAside,
  };

  // Whether devices the takers expect are still to come.
  [[nodiscard]] Company Coming() const;

  // Wakes the devices that wait on the feed, if any.
  void Wake() const;

  // Stores `pass_time` in the device's seat, if it holds one, and that it
  // renders no batch.
  void Show(std::optional<std::chrono::duration<double>> pass_time);

  Takers* takers_;
  // The feed whose waiting devices it wakes. Null without a feed.
  PassFeed* UMBRA_NULLABLE feed_;
  // The seat the device holds. None when every seat was held.
  std::optional<std::size_t> seat_;
  State state_ = State::kTaking;
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
