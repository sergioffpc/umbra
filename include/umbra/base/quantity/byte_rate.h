// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A rate of bytes per second, and the bytes it carries in a time
// (docs/adr/0069-quantities-carry-their-unit.md, rule 7). A link's
// bandwidth and a disk's throughput are such rates.
//
// A rate is not a size. A link of 12.5 GB/s holds no 12.5 GB. Only its
// product with a duration is a size, and umbra does no dimensional
// analysis (include/umbra/base/quantity/quantity.h). So that product is a
// named function, BytesIn:
//
//   // The bytes in flight that keep the link full.
//   const Bytes in_flight = BytesIn(bandwidth, round_trip);
//
// The file is host-only: a duration is a std::chrono duration, which a GPU
// does not have.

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
