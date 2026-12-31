// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The arithmetic with which a chosen region of a guiding field takes its
// lobes eight at a time (include/umbra/render/backend/guiding/chosen_region.h):
// how many lobes a group holds, the group's numbers, and an exponential that
// the processor computes for eight numbers at once.
//
// The problem. A processor computes one operation on eight floats at once,
// in one register, when every step of a loop is a multiplication, an
// addition, a square root, a rounding or a choice between two numbers. A call
// to the C library's exponential is none of these, and makes the loop take
// one lobe at a time.
//
// The solution. FastExp computes e^x with those steps alone: a power of 2,
// which is a float's exponent bits, times a polynomial. A loop over the eight
// numbers of a group (Lanes) then runs as one.
//
// The code is single-source (include/umbra/base/core/single_source.h), and
// neither allocates nor waits (docs/adr/0003-no-allocations-on-the-hot-path.md,
// docs/adr/0086-nothing-on-the-hot-path-waits.md).
//
// Sources:
// - Jean-Michel Muller, "Elementary Functions: Algorithms and
//   Implementation", 3rd edition, Birkhäuser, 2016: the exponential by a power
//   of 2 and a polynomial.

#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::guiding::guiding_internal {

// How many lobes a density sums at once: eight floats fill one AVX register of
// x86-64, and two NEON registers of arm64.
inline constexpr std::size_t kLanes = 8;

// Eight numbers, one per lobe of a group that a density or a product takes at
// once.
using Lanes = std::array<float, kLanes>;

// The number at `lane` of `numbers`.
UMBRA_HOST_DEVICE [[nodiscard]] inline float LaneOf(
    const Lanes& numbers, std::size_t lane) UMBRA_NONBLOCKING {
  return std::span<const float>(numbers).subspan(lane, 1).front();
}

// Puts `value` at `lane` of `numbers`.
UMBRA_HOST_DEVICE inline void SetLane(Lanes& numbers, std::size_t lane,
                                      float value) UMBRA_NONBLOCKING {
  std::span<float>(numbers).subspan(lane, 1).front() = value;
}

// e^x of `exponent`, x, which is at most 0: a density needs e^(−κ d²/2).
// Below −87, where e^x leaves the floats that keep their full precision, the
// result is 0.
//
// It splits x into a whole number k of halvings and a rest r: x = k ln 2 + r,
// with k = ⌊x / ln 2⌋ and r in [0, ln 2). Then e^x = 2^k e^r. 2^k is the float
// whose exponent bits hold k, and e^r is a polynomial of degree 7 in r, which
// matches it on [0, ln 2) to the precision of a float.
UMBRA_HOST_DEVICE [[nodiscard]] inline float FastExp(float exponent)
    UMBRA_NONBLOCKING {
  constexpr float kSmallest = -87.0F;
  // The polynomial's coefficients, from the highest power of r down.
  constexpr std::array<float, 8> kTerms = {
      2.7555381529964506626129150390625e-4F,
      1.304379315115511417388916015625e-3F,
      8.378830738365650177001953125e-3F,
      4.16539050638675689697265625e-2F,
      0.166668415069580078125F,
      0.4999999105930328369140625F,
      1.0F,
      1.0F,
  };
  const float clamped = std::fmax(exponent, kSmallest);
  const float halvings = std::floor(clamped * std::numbers::log2e_v<float>);
  const float rest = clamped - (halvings * std::numbers::ln2_v<float>);
  float power = 0.0F;
  for (const float term : kTerms) {
    power = (power * rest) + term;
  }
  // A float's exponent bits start at bit 23, and hold k + 127.
  const auto bits =
      static_cast<std::uint32_t>(static_cast<std::int32_t>(halvings) + 127)
      << 23U;
  return exponent < kSmallest ? 0.0F : power * std::bit_cast<float>(bits);
}

}  // namespace umbra::render::backend::guiding::guiding_internal

UMBRA_ASSUME_NONNULL_END
