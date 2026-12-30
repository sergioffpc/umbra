// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The devices that take zones of a product now, and the time that each shows
// the others. This file owns the seats of a product.
//
// Why devices look at each other. A device sizes its zone by its share by
// rate: its rate among the rates of all the devices that take
// (include/umbra/contract/pass/share_by_rate.h). Only a device itself knows
// how long its passes take. So it has to show that to the others.
//
// Seats. Each product has 63 seats, places in memory that every device can
// read. A device that starts to take zones joins: it takes a free seat, and is
// a taker. It writes one thing into its seat, after the steps that it renders:
// its time per pass of an image tile.
//
// It reads the other seats each time it sizes a zone. The values are atomics,
// and nobody locks. So a device may read a time that is one step old. That
// makes one zone a little too large or too small, and nothing else.
//
// The count. The product also counts the devices that take now. A device adds
// itself as it joins, and takes itself away as it leaves. A device that holds
// no seat, because all were held, counts too. Its time stays unseen, so the
// others take equal parts, as they do until every device shows a time.
//
// Devices to come. The product is told how many devices it expects, and a
// device can ask whether some are still to come (Company).
// include/umbra/contract/pass/zone_size.h says what a device does with the
// answer, at the start of a product.

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/share_by_rate.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// The most devices of one product whose times are kept. A machine has a few CPU
// NUMA nodes and GPUs, so 63 are plenty. A device past them renders like any
// other, and counts among the devices that take. Only its time stays unseen.
inline constexpr base::quantity::DeviceCount kMostTimedTakers{63};

// Whether every device that a product expects has joined it. Until then, a
// device does not see all those that will take zones.
enum class Company : std::uint8_t {
  // Every device the product expects has joined.
  kHere,
  // Devices the product expects are still to come.
  kToCome,
};

// The devices that take a product's zones now. Each ImageTileCounter holds
// one. Thread-safe, and lock-free.
class Takers {
 public:
  Takers() = default;
  Takers(const Takers&) = delete;
  Takers& operator=(const Takers&) = delete;
  Takers(Takers&&) = delete;
  Takers& operator=(Takers&&) = delete;
  ~Takers() = default;

  // Says that `devices` devices are to take the product's zones. Called once,
  // before any device joins. Until as many have joined, a device that starts
  // the product takes a small zone first
  // (include/umbra/contract/pass/zone_size.h).
  void Expect(base::quantity::DeviceCount devices) {
    expected_.store(devices.Value(), std::memory_order_relaxed);
  }

 private:
  friend class Taker;

  // Each seat's time per pass of an image tile, in seconds. 0 marks a free
  // seat, as all are at the start. A negative time marks a seat whose device
  // shows no time. The seats hold a raw double, because the standard promises
  // no lock-free atomic of a duration. Taker converts at its boundary.
  // Relaxed: a time sizes a zone, and publishes no data.
  std::array<std::atomic<double>, kMostTimedTakers.Value()> seats_{};
  // The devices that take now: those that joined, and have not left, as the
  // raw number an atomic adds to. Relaxed: it sizes a zone, and publishes no
  // data.
  std::atomic<std::uint32_t> count_{0};
  // The devices that Expect says, and those that ever joined, as raw numbers
  // that an atomic adds to. Relaxed: they size a zone, and publish no data.
  std::atomic<std::uint32_t> expected_{0};
  std::atomic<std::uint32_t> joined_{0};
};

// One device among a product's Takers, from its construction to its
// destruction. It runs on the device's thread.
class Taker {
 public:
  // Joins `takers` with `pass_time`, the device's time per pass of an image
  // tile, if it has one. `takers` outlives the Taker.
  Taker(Takers& takers UMBRA_LIFETIME_CAPTURE_BY_THIS,
        std::optional<std::chrono::duration<double>> pass_time);
  Taker(const Taker&) = delete;
  Taker& operator=(const Taker&) = delete;
  Taker(Taker&&) = delete;
  Taker& operator=(Taker&&) = delete;
  // Leaves the takers.
  ~Taker();

  // Shows `pass_time` to the other devices.
  void Publish(std::optional<std::chrono::duration<double>> pass_time);

  // The other devices that take now: how many they are, how many of them show
  // a time, and the rates of those added up.
  [[nodiscard]] OtherTakers Others() const;

  // Whether devices the takers expect are still to come.
  [[nodiscard]] Company company() const;

 private:
  Takers* takers_;
  // The seat the device holds. None when every seat was held.
  std::optional<std::size_t> seat_;
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
