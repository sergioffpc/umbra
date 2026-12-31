// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The method of largest remainders, which
// include/umbra/base/quantity/apportion.h explains.
//
// 1. Round each part down to whole seats, and keep its remainder.
// 2. Sort the parts by their remainders, the largest first. The sort is stable:
//    two equal remainders keep the parts' order.
// 3. Give the seats left in that order, one each.
//
// A remainder is less than one seat, and a float cannot hold every such number
// exactly. So the code counts it in units of 1/whole of a seat, where it is a
// whole number. For a part of 2 out of 7 and 100 seats, 2 · 100 = 200, and 200
// divided by 7 is 28 with a remainder of 4. The part gets 28 seats, and lost
// 4/7 of one. No rounding decides which remainder is larger.

#include "umbra/base/quantity/apportion.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <span>
#include <vector>

namespace umbra::base::quantity {

std::vector<std::uint64_t> Apportion(std::span<const std::uint64_t> parts,
                                     std::uint64_t whole, std::uint64_t seats) {
  std::vector<std::uint64_t> given(parts.size(), 0);
  if (whole == 0) {
    return given;
  }
  // Holds what each part loses in the rounding down, in 1/whole of a seat.
  std::vector<std::uint64_t> remainders;
  remainders.reserve(parts.size());
  std::uint64_t handed = 0;
  std::size_t index = 0;
  for (const std::uint64_t part : parts) {
    const std::uint64_t scaled = part * seats;
    given.at(index) = scaled / whole;
    remainders.push_back(scaled % whole);
    handed += given.at(index);
    ++index;
  }
  std::vector<std::size_t> order(parts.size());
  std::ranges::iota(order, std::size_t{0});
  std::ranges::stable_sort(order,
                           [&remainders](std::size_t left, std::size_t right) {
                             return remainders.at(left) > remainders.at(right);
                           });
  for (const std::size_t next : order) {
    if (handed >= seats || remainders.at(next) == 0) {
      break;
    }
    ++given.at(next);
    ++handed;
  }
  return given;
}

}  // namespace umbra::base::quantity
