// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A fraction: a share of a whole, from 0, none of it, to 1, all of it
// (docs/adr/0069-quantities-carry-their-unit.md, rule 7). This file owns what a
// fraction is. Examples are the part of a frame's passes that one device
// rendered, and how much of a pixel a thing covers. Another is a property of a
// material that goes from none to all, such as its roughness.
//
// The problem. The same share can be written as 0.25 or as 25%. As plain
// numbers, 0.25 and 25 look alike to the compiler. Code that takes one for the
// other is a hundred times off. And a share below 0 or above 1 means nothing,
// but a plain float holds it all the same.
//
// The solution. A Fraction holds a float that is always within [0, 1]. That is
// an invariant, a condition that is true whenever the code is right
// (include/umbra/base/core/safety.h). The constructor asserts it: a debug build
// aborts at a number outside [0, 1], or at a NaN
// (docs/adr/0059-invariants-no-type-expresses-are-asserted.md).
//
// Percentages. A percentage has no type. It is only how a person reads a
// fraction: 0.125 is written as "12.5%"
// (include/umbra/base/quantity/quantity_format.h).
//
// Making a fraction. The constructor makes one from a raw number, at the
// boundary where that number is first known to be a share. Value() reads the
// number back. Two functions make the fractions that most code needs:
//
//   // The share of the frame's time its threads were held back.
//   const Fraction held = ShareOf(throttled.count(), time.count());
//   // A percentage rounded to a whole number before it is written.
//   const Fraction rounded = FromHundredths(29);
//
// A Fraction is single-source, for CPUs and GPUs
// (include/umbra/base/core/single_source.h). It is laid out in memory as its
// float.

#pragma once

#include <compare>
#include <cstdint>
#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::quantity {

// A share of a whole, within [0, 1]. A default fraction is zero.
class Fraction {
 public:
  constexpr Fraction() = default;

  // The share `value`, within [0, 1]. A debug build aborts otherwise. The
  // check costs a Release build nothing, since the hot path makes fractions
  // (docs/adr/0003-no-allocations-on-the-hot-path.md).
  UMBRA_HOST_DEVICE constexpr explicit Fraction(float value) : value_(value) {
    // A fraction is laid out as its float, so a GPU reads it as the host
    // wrote it.
    static_assert(sizeof(Fraction) == sizeof(float));
    static_assert(std::is_trivially_copyable_v<Fraction>);
    UMBRA_EXPECTS(value >= 0.0F && value <= 1.0F,
                  "a fraction is a share, within [0, 1]");
  }

  // The raw share, for a boundary to hand over.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr float Value() const {
    return value_;
  }

  // Two fractions are equal when their shares are.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr bool operator==(
      Fraction lhs, Fraction rhs) = default;

  // Fractions order as their shares do.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr auto operator<=>(
      Fraction lhs, Fraction rhs) = default;

 private:
  // The share, within [0, 1].
  float value_{};
};

// The hundredths of a whole. A percentage counts a share in them, so this
// is the one number that turns a share into a percentage and back.
inline constexpr std::uint32_t kHundredths = 100;

// The share that `part` is of `whole`, both counted in one unit: 1 of 4 is
// 0.25.
//
// Whatever was measured, the result is a fraction. A part above its whole is
// the whole share, 1. A part below 0, or a NaN, is none of it, 0. A whole that
// is not above 0 has no part, so its share is 0 too.
template <typename Number>
  requires std::is_arithmetic_v<Number>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Fraction ShareOf(Number part,
                                                           Number whole) {
  if (!(whole > Number{})) {
    return {};
  }
  const double ratio = static_cast<double>(part) / static_cast<double>(whole);
  if (!(ratio > 0.0)) {
    return {};
  }
  return Fraction(ratio < 1.0 ? static_cast<float>(ratio) : 1.0F);
}

// The share of `hundredths` parts of a whole that is cut into a hundred: 29
// give 0.29. Some percentages are rounded in their own way, such as down, or so
// that several add up to 100% (include/umbra/base/quantity/apportion.h). They
// become fractions here. More than a hundred parts give 1.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Fraction FromHundredths(
    std::uint64_t hundredths) {
  return ShareOf(hundredths, std::uint64_t{kHundredths});
}

// The number of the percentage that `share` is: 17.5 for 0.175. It may have
// decimals. It is the one place a share becomes that number, for what rounds it
// and what writes it (include/umbra/base/quantity/quantity_format.h).
//
// The number is rounded to its fourth decimal, because a float holds only about
// seven digits. 7 of 40 is 17.5 hundredths, but its float gives 17.4999997. To
// the nearest whole number, 17.5 goes up to 18, and 17.4999997 would go down to
// 17. The rounding to the fourth decimal gives 17.5 back. Four decimals are
// within the digits that the float holds.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr double HundredthsOf(Fraction share) {
  constexpr double kDecimals = 1e4;
  constexpr double kHalf = 0.5;
  const double hundredths = static_cast<double>(share.Value()) * kHundredths;
  return static_cast<double>(
             static_cast<std::uint64_t>((hundredths * kDecimals) + kHalf)) /
         kDecimals;
}

// The share nearest to `share` that is a whole number of hundredths. A half
// rounds up. A percentage without decimals writes such a share exactly, so the
// share compares as it reads. Unrounded, 0.249 would read "25%", and still be
// below a limit of 25%.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Fraction RoundToHundredths(
    Fraction share) {
  constexpr double kHalf = 0.5;
  return FromHundredths(
      static_cast<std::uint64_t>(HundredthsOf(share) + kHalf));
}

}  // namespace umbra::base::quantity

UMBRA_ASSUME_NONNULL_END
