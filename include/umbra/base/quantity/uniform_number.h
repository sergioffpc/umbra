// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A uniform number: a random number from 0 up to, but not including, 1, where
// every part of that range is as likely as any other. This file owns what a
// uniform number is.
//
// A renderer makes its choices from such numbers. The sampler draws them
// (include/umbra/render/backend/sampler/sampler.h), and the render backend
// turns each into a choice: a wavelength, a light, a point on a light, a
// lobe, a direction, a place in a pixel. Turning a uniform number into a value
// drawn by another rule is an inversion (GLOSSARY.md, Inversion). For example,
// a light chosen among three, with chances 0.5, 0.25 and 0.25, is the first
// for a number below 0.5, the second for one below 0.75, and the third for the
// rest:
//
//   0            0.5        0.75         1
//   ├─────────────┼──────────┼───────────┤
//      light 1       light 2    light 3
//
// The problem. A uniform number looks like any other float, and nothing then
// says where its range ends. A formula may need it to stay below 1: a draw
// that takes the logarithm of 1 − u fails at u = 1, and in the drawing above,
// 1 belongs to no light. A share of a whole, such as a roughness, is a number
// from 0 to 1 too, but it is no draw, and it may be 1
// (include/umbra/base/quantity/fraction.h).
//
// The solution. A UniformNumber holds a float that is always within [0, 1):
// 0 is one, 1 is not. That is an invariant, a condition that is true whenever
// the code is right (include/umbra/base/core/safety.h). The constructor
// asserts it: a debug build aborts at 1, at a number outside the range, or at
// a NaN (docs/adr/0059-invariants-no-type-expresses-are-asserted.md). It is
// not a Fraction, and neither converts to the other.
//
// Making one. The constructor makes one from a raw number, at the boundary
// where that number is first known to be a uniform number: where the sampler
// hands it out, or where a draw stretches the part of a number that fell in
// one choice back to [0, 1). Value() reads the number back. Two uniform
// numbers drawn together form a point of the unit square,
// Point2f<UnitSquare> (include/umbra/base/math/plane.h), which gives each of
// them alone.
//
// A UniformNumber is single-source, for CPUs and GPUs
// (include/umbra/base/core/single_source.h). It is laid out in memory as its
// float, so a GPU reads it as the host writes it.

#pragma once

#include <compare>
#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::quantity {

// A random number within [0, 1), each part of the range as likely as any
// other. A default uniform number is 0.
class UniformNumber {
 public:
  constexpr UniformNumber() = default;

  // The uniform number `value`, within [0, 1). A debug build aborts
  // otherwise. The check costs a Release build nothing, so the hot path makes
  // uniform numbers freely (docs/adr/0003-no-allocations-on-the-hot-path.md).
  UMBRA_HOST_DEVICE constexpr explicit UniformNumber(float value)
      : value_(value) {
    // A uniform number is laid out as its float, so a GPU reads it as the
    // host wrote it.
    static_assert(sizeof(UniformNumber) == sizeof(float));
    static_assert(std::is_trivially_copyable_v<UniformNumber>);
    UMBRA_EXPECTS(value >= 0.0F && value < 1.0F,
                  "a uniform number is a draw within [0, 1)");
  }

  // The raw number, for a formula to compute with.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr float Value() const {
    return value_;
  }

  // Two uniform numbers are equal when their floats are.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr bool operator==(
      UniformNumber lhs, UniformNumber rhs) = default;

  // Uniform numbers order as their floats do.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr auto operator<=>(
      UniformNumber lhs, UniformNumber rhs) = default;

 private:
  // The number, within [0, 1).
  float value_{};
};

// The largest uniform number: the largest float below 1, 1 − 2⁻²⁴. A formula
// whose result rounds up to 1 takes it in place of 1.
inline constexpr UniformNumber kLargestUniformNumber(0x1.fffffep-1F);

}  // namespace umbra::base::quantity

UMBRA_ASSUME_NONNULL_END
