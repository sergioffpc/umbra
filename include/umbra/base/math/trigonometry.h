// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The trigonometric functions umbra computes with. They take and return
// angles in radians and nothing else (include/umbra/base/quantity/quantity.h).
// UsdLux and IES files author angles in degrees. Taking the sine of such an
// angle does not compile. Imath has no trigonometric functions of its own. It
// deprecates its wrappers in favor of the standard library's functions,
// which these forward to (docs/adr/0069-quantities-carry-their-unit.md). The
// file is single-source, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// The cosine between two directions takes no angle at all (see Cosine in
// include/umbra/base/math/direction.h).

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
