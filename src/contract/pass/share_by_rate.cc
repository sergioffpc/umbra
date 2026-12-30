// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the share by rate is computed.
// include/umbra/contract/pass/share_by_rate.h says what the share is, and
// where its formula comes from.
//
// The share and the work in a time are both computed as real numbers, and
// both become whole passes of image tiles in one place, Whole:
//
// 1. A number that ends within a thousandth above a whole number rounds down
//    to it. The division of the rates leaves such an excess: of 100, half of
//    the part of a rate of 1.1 beside one of 1.4 comes out as
//    22.000000000000004, which is 22 and not 23.
// 2. Any other number rounds up, so that the shares of all the takers cover
//    the work.
// 3. The result is at least one pass of an image tile, and at most 2⁶², which
//    a count of 64 bits holds.

#include "umbra/contract/pass/share_by_rate.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>

#include "umbra/base/quantity/numbered.h"

namespace umbra::contract::pass {

namespace {

// A thousandth of a pass of an image tile. An amount of work that ends this
// close above a whole number rounds down, since the excess is a rounding
// error.
constexpr double kRounding = 1e-3;

// The most work that Whole gives: 2⁶² passes of image tiles.
constexpr double kMost = 0x1p62;

// The whole passes of image tiles of `work`, as the file description says.
base::quantity::ImageTilePassTotal Whole(double work) {
  return base::quantity::ImageTilePassTotal(static_cast<std::uint64_t>(
      std::clamp(std::ceil(work - kRounding), 1.0, kMost)));
}

}  // namespace

std::optional<WorkRate> RateOf(
    std::optional<std::chrono::duration<double>> pass_time) {
  if (!pass_time.has_value() ||
      *pass_time <= std::chrono::duration<double>::zero()) {
    return std::nullopt;
  }
  return WorkRate(1.0 / pass_time->count());
}

base::quantity::ImageTilePassTotal WorkIn(WorkRate rate,
                                          std::chrono::duration<double> time) {
  return Whole(rate.Value() * time.count());
}

base::quantity::ImageTilePassTotal ShareByRate(
    base::quantity::ImageTilePassTotal left, std::optional<WorkRate> rate,
    const OtherTakers& others) {
  if (others.count == TakerCount()) {
    return kAllWork;
  }
  const auto work = static_cast<double>(left.Value());
  if (rate.has_value() && others.rated >= others.count) {
    // L · r / (2 · (r + R)).
    return Whole(work * (*rate / (*rate + others.rate_together)) / 2.0);
  }
  // L / (2 · N), with the taker itself among the N.
  return Whole(work /
               (2.0 * (static_cast<double>(others.count.Value()) + 1.0)));
}

}  // namespace umbra::contract::pass
