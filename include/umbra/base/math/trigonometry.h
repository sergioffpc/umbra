// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The sine, the cosine and the arc cosine, of angles in radians only.
//
// The problem. An angle can be given in degrees or in radians, where a half
// turn is 180° or π (include/umbra/base/quantity/quantity.h). The standard
// library's std::sin takes radians, as a plain number. Scenes (UsdLux) and
// files that describe lamps (IES) give degrees. std::sin(30.0) compiles, and
// gives the sine of 30 radians, −0.988, where the sine of 30° is 0.5.
//
// The solution. The functions here take a quantity::Radians, and nothing else.
// An angle in degrees does not compile until the code converts it
// (docs/adr/0069-quantities-carry-their-unit.md).
//
// They forward to the standard library. Imath has no trigonometric functions of
// its own: it deprecates its wrappers in favor of the standard library's. The
// file is single-source (include/umbra/base/core/single_source.h), and never
// allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// The cosine of the angle between two directions needs no angle at all (see
// Cosine in include/umbra/base/math/direction.h).

#pragma once

#include <cmath>
#include <concepts>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::math {

// The sine of `angle`, within [−1, 1].
template <std::floating_point T>
UMBRA_HOST_DEVICE [[nodiscard]] inline T Sin(quantity::Radians<T> angle)
    UMBRA_NONBLOCKING {
  return std::sin(angle.Value());
}

// The cosine of `angle`, within [−1, 1].
template <std::floating_point T>
UMBRA_HOST_DEVICE [[nodiscard]] inline T Cos(quantity::Radians<T> angle)
    UMBRA_NONBLOCKING {
  return std::cos(angle.Value());
}

// The angle within [0, π] whose cosine is `cosine`. It is NaN when `cosine`
// lies outside [−1, 1], as a cosine that rounding pushed past 1 does. So
// the caller clamps such a cosine first.
template <std::floating_point T>
UMBRA_HOST_DEVICE [[nodiscard]] inline quantity::Radians<T> Acos(T cosine)
    UMBRA_NONBLOCKING {
  return quantity::Radians<T>(std::acos(cosine));
}

}  // namespace umbra::base::math

UMBRA_ASSUME_NONNULL_END
