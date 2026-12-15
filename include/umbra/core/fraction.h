// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A fraction: a share of a whole, a number within [0, 1]
// (docs/adr/0069-quantities-carry-their-unit.md, rule 7). This file owns
// what a share is: the part of a frame's passes a device took, the
// coverage of a pixel, a parameter of a material that goes from none to
// all, such as a roughness.
//
// A share and a percentage are both numbers, and one taken for the other
// is a hundred times off; a share outside [0, 1] means nothing. A Fraction
// holds a float that is a share by invariant, asserted where it is made
// (docs/adr/0059-invariants-no-type-expresses-are-asserted.md): a NaN, or
// a number outside [0, 1], aborts a debug build. A percentage is no type,
// only the way a fraction is written for a person
// (include/umbra/core/quantity_format.h: "12.5 %").
//
// A raw number becomes a fraction by the explicit constructor, at a
// boundary, where it is first known to be a share, and is read back by
// Value():
//
//   // The share of the passes this device rendered, of the frame's.
//   const Fraction share(static_cast<float>(done) /
//                        static_cast<float>(total));
//
// A Fraction is single-source (include/umbra/core/single_source.h), laid
// out as its float.

#pragma once

#include <compare>
#include <type_traits>

#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core {

// A share of a whole, within [0, 1]. A default fraction is none, zero.
class Fraction {
 public:
  constexpr Fraction() = default;

  // The share `value`, within [0, 1]; a debug build aborts otherwise. The
  // check costs a Release build nothing, as the hot path makes fractions
  // (docs/adr/0003-no-allocations-on-the-hot-path.md).
  UMBRA_HOST_DEVICE constexpr explicit Fraction(float value) : value_(value) {
    // Laid out as its float, so that a GPU reads it as the host wrote it.
    static_assert(sizeof(Fraction) == sizeof(float));
    static_assert(std::is_trivially_copyable_v<Fraction>);
    UMBRA_DEBUG_ASSERT(value >= 0.0F && value <= 1.0F,
                       "a fraction is a share, within [0, 1]");
  }

  // The raw share, for a boundary to hand over.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr float Value() const {
    return value_;
  }

  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr bool operator==(
      Fraction lhs, Fraction rhs) = default;

  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr auto operator<=>(
      Fraction lhs, Fraction rhs) = default;

 private:
  // The share, within [0, 1].
  float value_{};
};

}  // namespace umbra::core

UMBRA_ASSUME_NONNULL_END
