// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Shares of a whole, rounded to whole numbers that still add up. This file owns
// the method that does it, the method of largest remainders, also called
// Hamilton's method. Two places use it:
//
// - the percentages of a product's passes that each device rendered, in its
//   debug lines;
// - the cluster map, which shows how much of a render each machine and each of
//   its devices did (include/umbra/coordinator/run/cluster_map.h). Its rows
//   must add up to 100%, as the passes they count do.
//
// The problem. Three devices each render a third of an image. Each share is
// 33.33%, which rounds to 33%. The three then add up to 99%. Rounding each
// share on its own does not keep the sum.
//
// The method. There is a fixed number of units to give out, such as the 100 of
// a percentage. The method is also used in elections, where the units are the
// seats of a parliament. So the code calls each unit a seat.
//
// 1. Give each part its share of the seats, rounded down. A few seats may be
//    left.
// 2. Give the seats left, one each, to the parts that lost the most in the
//    rounding. What a part lost is its remainder. When two parts lost the same,
//    the earlier one comes first, so the same parts always round alike.
//
// The seats then add up to those there were to give. For example, three devices
// render 1, 2 and 4 of 7 passes, and there are 100 seats:
//
//   exact shares:              14.29  28.57  57.14
//   rounded down:              14     28     57      99, 1 left
//   to the largest remainder:  14     29     57      100
//
// The second device lost 0.57 of a seat, more than the others, so it gets the
// one left.
//
// Sources:
// - Michel L. Balinski and H. Peyton Young, "Fair Representation: Meeting the
//   Ideal of One Man, One Vote", Yale University Press, 1982; Hamilton's
//   method.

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
