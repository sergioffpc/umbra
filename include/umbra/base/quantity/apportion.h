// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Shares of a whole, rounded to whole numbers that still add up. Two places
// use them:
//
// - the percentages of a product's passes that each device rendered, in
//   its debug lines;
// - the percentages of a render's passes in the cluster map
//   (include/umbra/coordinator/run/cluster_map.h). Its rows must add up to
//   100%, as the passes they count do.
//
// Rounding each share on its own does not add up. Three parts of a third
// each round to 33% apiece, 99% in all.
//
// Hamilton's method, of largest remainders, does add up. The shares are
// called seats. Hamilton's method works in two steps:
//
// 1. Give each part its share of the seats, rounded down.
// 2. Give the seats left, one each, to the parts that lost the most in the
//    rounding. A tie goes to the earlier part, so the same parts always
//    round alike.
//
// The seats then add up to those handed out. For example:
//
//   parts 1, 2, 4 of 7, 100 seats:  14.29  28.57  57.14
//   rounded down:                   14     28     57      99, 1 left
//   to the largest remainder:       14     29     57      100
//
// Sources:
// - Michel L. Balinski and H. Peyton Young, "Fair Representation: Meeting
//   the Ideal of One Man, One Vote", Yale University Press, 1982;
//   Hamilton's method.

#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::quantity {

// Gives each of `parts` its share of `seats` by Hamilton's method, in the
// parts' order. Each part is a part of `whole`.
//
// The seats add up to `seats` when the parts add up to `whole`. When the
// parts fall short of `whole`, the seats add up to fewer. The seats
// missing are the share of what no part holds. A `whole` of 0 gives every
// part 0. `part · seats` must fit 64 bits.
[[nodiscard]] std::vector<std::uint64_t> Apportion(
    std::span<const std::uint64_t> parts, std::uint64_t whole,
    std::uint64_t seats);

}  // namespace umbra::base::quantity

UMBRA_ASSUME_NONNULL_END
