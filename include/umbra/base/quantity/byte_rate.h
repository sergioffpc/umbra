// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A byte rate: how many bytes pass in a second, such as over a network link or
// from a disk (docs/adr/0069-quantities-carry-their-unit.md, rule 7).
//
// A rate is not a size. A link that carries 12.5 GB each second does not hold
// 12.5 GB. How much it carries depends on how long it runs. So a rate and a
// size have different types, which do not mix, and only a rate times a duration
// is a size. umbra gives such a product a named function
// (include/umbra/base/quantity/quantity.h). This one is BytesIn.
//
// For example, a machine sends data to another, and hears back after a round
// trip of 500 µs. A link of 12.5 GB/s that is kept busy meanwhile carries
// 12.5 GB/s · 500 µs = 6.25 MB. Those bytes are in flight: sent, and not yet
// confirmed. The sender keeps room for them
// (include/umbra/network/transport/tcp_transport.h):
//
//   // The bytes in flight that keep the link full.
//   const Bytes in_flight = BytesIn(bandwidth, round_trip);
//
// The file is host-only: a duration is a std::chrono duration, which a GPU does
// not have.

#pragma once

#include <chrono>
#include <cstdint>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::quantity {

// Bytes per second are the unit of a rate of bytes. The rate scales by
// binary prefixes, as its bytes do.
struct BytePerSecond {
  static constexpr UnitScaling kScaling = UnitScaling::kBinary;
  static constexpr std::string_view kSymbol = "B/s";
};

// A rate in bytes per second.
using BytesPerSecond = Quantity<BytePerSecond, std::uint64_t>;

// The bytes that `rate` carries in `time`, rounded to the nearest byte.
// `time` is not negative.
template <typename Rep, typename Period>
[[nodiscard]] constexpr Bytes BytesIn(BytesPerSecond rate,
                                      std::chrono::duration<Rep, Period> time) {
  const double seconds = std::chrono::duration<double>(time).count();
  UMBRA_EXPECTS(seconds >= 0.0, "a rate carries bytes over a time, not before");
  constexpr double kHalf = 0.5;
  return Bytes(static_cast<std::uint64_t>(
      (static_cast<double>(rate.Value()) * seconds) + kHalf));
}

}  // namespace umbra::base::quantity

UMBRA_ASSUME_NONNULL_END
