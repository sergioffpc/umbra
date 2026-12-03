// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Shares of a whole rounded to whole numbers that still add up: the
// percentages of the passes each device rendered of a product in its debug
// lines, and the percentages of a render's passes in the cluster map
// (include/umbra/coordinator/cluster_map.h), whose rows must add up to
// 100% as the passes they count do.
//
// Rounding each share on its own does not: three parts of a third each
// round to 33% apiece, 99% in all. Hamilton's method, of largest
// remainders, gives each part its share of the seats rounded down, then
// the seats left one each to the parts that lost the most in the rounding,
// so that the seats add up to those handed out. A tie goes to the earlier
// part, so that the same parts always round alike.
//
//   parts 1, 2, 4 of 7, 100 seats:  14.29  28.57  57.14
//   rounded down:                   14     28     57      99, 1 left
//   to the largest remainder:       14     29     57      100
//
// Sources:
// - Michel L. Balinski and H. Peyton Young, "Fair Representation: Meeting
//   the Ideal of One Man, One Vote", Yale University Press, 1982;
//   Hamilton's method.

#ifndef UMBRA_CORE_APPORTION_H_
#define UMBRA_CORE_APPORTION_H_

#include <cstdint>
#include <span>
#include <vector>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core {

// Each of `parts`, a part of `whole`, given its share of `seats` by
// Hamilton's method, in the parts' order: the seats add up to `seats` when
// the parts add up to `whole`, and to fewer, the share of what no part
// holds, when they fall short of it. A `whole` of 0 gives every part 0.
// `part · seats` must fit 64 bits.
[[nodiscard]] std::vector<std::uint64_t> Apportion(
    std::span<const std::uint64_t> parts, std::uint64_t whole,
    std::uint64_t seats);

}  // namespace umbra::core

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CORE_APPORTION_H_
