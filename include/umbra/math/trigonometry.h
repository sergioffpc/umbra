// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The trigonometric functions umbra computes with, which take and give
// angles in radians and nothing else (include/umbra/core/quantity.h), so
// that an angle in degrees, as UsdLux and IES files author them, does not
// compile where a sine is taken of it. Imath has none of its own: it
// deprecates its wrappers in favor of the standard library's functions,
// which these forward to (docs/adr/0069-quantities-carry-their-unit.md).
// Single-source, and never allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// The cosine between two directions takes no angle at all: see Cosine in
// include/umbra/math/direction.h.

#pragma once

#include <cmath>
#include <concepts>

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::math {

// The sine of `angle`, within [−1, 1].
template <std::floating_point T>
UMBRA_HOST_DEVICE [[nodiscard]] inline T Sin(core::Radians<T> angle)
    UMBRA_NONBLOCKING {
  return std::sin(angle.Value());
}

// The cosine of `angle`, within [−1, 1].
template <std::floating_point T>
UMBRA_HOST_DEVICE [[nodiscard]] inline T Cos(core::Radians<T> angle)
    UMBRA_NONBLOCKING {
  return std::cos(angle.Value());
}

// The angle within [0, π] whose cosine is `cosine`; NaN when `cosine` is
// outside [−1, 1], as a cosine that rounding pushed past 1 is: its caller
// clamps it first.
template <std::floating_point T>
UMBRA_HOST_DEVICE [[nodiscard]] inline core::Radians<T> Acos(T cosine)
    UMBRA_NONBLOCKING {
  return core::Radians<T>(std::acos(cosine));
}

}  // namespace umbra::math

UMBRA_ASSUME_NONNULL_END
