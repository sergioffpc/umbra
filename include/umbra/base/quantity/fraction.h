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
// type. It is only how a fraction is written for a person: "12.5 %"
// (include/umbra/base/quantity/quantity_format.h).
//
// The explicit constructor makes a fraction from a raw number. It stands
// at a boundary, where the number is first known to be a share. Value()
// reads the number back:
//
//   // The share of the passes this device rendered, of the frame's.
//   const Fraction share(static_cast<float>(done) /
//                        static_cast<float>(total));
//
// A Fraction is single-source (include/umbra/base/core/single_source.h). It is
// laid out as its float.

#pragma once

#include <compare>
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

}  // namespace umbra::base::quantity

UMBRA_ASSUME_NONNULL_END
