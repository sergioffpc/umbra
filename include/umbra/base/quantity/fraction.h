// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A fraction is a share of a whole: a number within [0, 1]
// (docs/adr/0069-quantities-carry-their-unit.md, rule 7). This file owns
// what a share is. Examples are the part of a frame's passes a device
// took, the coverage of a pixel, and a material parameter that goes from
// none to all, such as a roughness.
//
// A share and a percentage are both numbers. One taken for the other is a
// hundred times off. A share outside [0, 1] means nothing.
//
// A Fraction holds a float that is a share by invariant. The constructor
// asserts the invariant
// (docs/adr/0059-invariants-no-type-expresses-are-asserted.md). A NaN, or
// a number outside [0, 1], aborts a debug build. A percentage is not a
// type. It is only how a fraction is written for a person: "12.5%"
// (include/umbra/base/quantity/quantity_format.h).
//
// The explicit constructor makes a fraction from a raw number. It stands
// at a boundary, where the number is first known to be a share. Value()
// reads the number back. Two functions make the fractions most code needs:
//
//   // The share of the frame's time its threads were held back.
//   const Fraction held = ShareOf(throttled.count(), time.count());
//   // A percentage rounded to a whole number before it is written.
//   const Fraction rounded = FromHundredths(29);
//
// A Fraction is single-source (include/umbra/base/core/single_source.h). It is
// laid out as its float.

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

// The share that `part` is of `whole`, both counted in one unit. A whole
// that is not above 0 has no part: its share is 0. A part above its whole
// is the whole share, and a part below 0 or a NaN is none. So a measured
// ratio is a fraction whatever was measured.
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

// The share of `hundredths` parts of a whole cut into a hundred. A
// percentage that is rounded its own way becomes a fraction here: rounded
// down, or rounded so that several add up to the whole
// (include/umbra/base/quantity/apportion.h). More than a hundred parts are the
// whole share.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Fraction FromHundredths(
    std::uint64_t hundredths) {
  return ShareOf(hundredths, std::uint64_t{kHundredths});
}

// The hundredths of a whole that `share` is, which may hold a part of one:
// the number of its percentage. It is the one place a share becomes that
// number, for what rounds it and what writes it
// (include/umbra/base/quantity/quantity_format.h).
//
// A fraction's float holds about seven digits. 7 of 40 is 17.5 hundredths,
// and its float gives 17.4999997. Rounded as it is, a half would round down.
// So the hundredths are first rounded to their fourth decimal, which is
// within the float's digits. A tie is then a tie again.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr double HundredthsOf(Fraction share) {
  constexpr double kDecimals = 1e4;
  constexpr double kHalf = 0.5;
  const double hundredths = static_cast<double>(share.Value()) * kHundredths;
  return static_cast<double>(
             static_cast<std::uint64_t>((hundredths * kDecimals) + kHalf)) /
         kDecimals;
}

// The share nearest to `share` that is a whole number of hundredths. A half
// rounds up. A percentage without decimals writes such a share exactly. So
// a share rounded here compares as it reads: one that reads "25%" is not
// below a limit of 25 hundredths.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Fraction RoundToHundredths(
    Fraction share) {
  constexpr double kHalf = 0.5;
  return FromHundredths(
      static_cast<std::uint64_t>(HundredthsOf(share) + kHalf));
}

}  // namespace umbra::base::quantity

UMBRA_ASSUME_NONNULL_END
