// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The devices that take passes of a product now, and what each shows the
// others. This file owns how a slow device steps aside.
//
// Why devices look at each other. A device sizes its batch by the other
// devices' speeds, so that no slow device ends long after the rest
// (include/umbra/contract/pass/batch_size.h). Only a device itself knows how
// long its passes take. So it has to show that to the others.
//
// Seats. Each product has 63 seats, places in memory that every device can
// read. A device that starts to take passes joins: it takes a free seat, and is
// a taker. It writes two things into its seat:
//
// - its time per pass, after each batch;
// - when the batch that it now renders should end, before each batch.
//
// It reads the other seats each time it sizes a batch. The values are atomics,
// and nobody locks. So a device may read a time that is one batch old. That
// makes one batch a little too large or too small, and nothing else.
//
// Stepping aside. A device may find that the faster devices will render the
// last passes sooner than it could
// (docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md).
// It then steps aside: it takes none, and no longer counts among the takers. It
// has two ways to go on:
//
// - On a render node, a feed brings the passes, and the device waits on it.
//   More passes may come, or a faster device may leave or fail. The device then
//   steps back in, and sizes a batch again (PassFeed::AwaitChange,
//   include/umbra/contract/pass/pass_feed.h).
// - With no feed, it leaves the product.
//
// The last taker. Two devices could each read that the other is faster, since
// the times they read may be old. If both stepped aside, nobody would render
// the last passes. So a device may step aside only while another taker is left.
// The takers' count decides that in one atomic step. So the last taker always
// stays, and takes the passes.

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

// The devices that take a product's passes now. Each PassCounter holds one.
// Thread-safe, and lock-free.
class Takers {
 public:
  Takers() = default;
  Takers(const Takers&) = delete;
  Takers& operator=(const Takers&) = delete;
  Takers(Takers&&) = delete;
  Takers& operator=(Takers&&) = delete;
  ~Takers() = default;

  // Says that `devices` devices are to take the product's passes. Called once,
  // before any device joins. Until as many have joined, a device that starts
  // the product takes one pass first
  // (include/umbra/contract/pass/batch_size.h).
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

  // Each seat's time per pass, in seconds. 0 marks a free seat, as all are at
  // the start. A negative time marks a seat whose device shows no time. The
  // seats hold a raw double, because the standard promises no lock-free atomic
  // of a duration. Taker converts at its boundary. Relaxed: a time sizes a
  // batch, and publishes no data.
  std::array<std::atomic<double>, kMostTimedTakers.Value()> seats_{};
  // When each seat's device ends the batch it renders, as ticks of
  // std::chrono::steady_clock. 0 when it renders none, or none it timed.
  // Raw ticks for the same reason as the seats.
  std::array<std::atomic<std::int64_t>, kMostTimedTakers.Value()> ends_{};
  // See count(), as the raw number an atomic adds to. Relaxed: a device that
  // steps aside checks the count and lowers it in one read-modify-write. So two
  // devices never both find another taker left when there are only the two of
  // them.
  std::atomic<std::uint32_t> count_{0};
  // The devices that Expect says, and those that ever joined, as raw numbers
  // that an atomic adds to. Relaxed: they size a batch, and publish no data.
  std::atomic<std::uint32_t> expected_{0};
  std::atomic<std::uint32_t> joined_{0};
};

// What came of a device that asked to step aside. See Taker::StepAside.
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
  // Joins `takers` with `pass_time`, the device's time per pass, if it has one.
  // As the device leaves or steps aside, it wakes the devices that wait on
  // `feed`, if any (PassFeed::OnTakersChanged), since the passes that they left
  // may now be theirs. `feed` outlives the Taker.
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

  // Shows the other devices that the device renders until `end`, as a device
  // of zones does: it holds zones, and renders their image tiles side by side.
  void RendersUntil(std::chrono::steady_clock::time_point end);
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
