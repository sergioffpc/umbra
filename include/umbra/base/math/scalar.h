// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The functions of one number: the interpolation, the clamp, and two tests.
//
// - Lerp finds the number part of the way between two others. Interpolation is
//   explained in include/umbra/base/math/values.h.
// - Clamp brings a number into a range.
// - IsFinite tells a number from an infinity and from a NaN.
// - IsWithinUnit tells whether a number lies in [0, 1], as the coordinates of
//   a point of the unit square and fractions do.
//
// The first three forward to Imath's
// (docs/adr/0067-the-rest-of-imath-carries-its-space.md), so that the modules
// that need them do not name Imath. The file is single-source
// (include/umbra/base/core/single_source.h), and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).

#pragma once

#include <Imath/ImathFun.h>

#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::math {

// The number `fraction` of the way from `start` to `end`, as Imath's lerp
// gives it: (1 − fraction) start + fraction end. For example, 0.25 of the
// way from 2 to 6 is 3.
template <typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr T Lerp(
    T start, std::type_identity_t<T> end,
    std::type_identity_t<T> fraction) UMBRA_NONBLOCKING {
  return Imath::lerp(start, end, fraction);
}

// `value` within [`low`, `high`], as Imath's clamp gives it. A value below
// the range becomes `low`, and a value above it `high`. A NaN is neither
// below nor above, and stays NaN.
template <typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr T Clamp(
    T value, std::type_identity_t<T> low,
    std::type_identity_t<T> high) UMBRA_NONBLOCKING {
  return Imath::clamp(value, low, high);
}

// Whether `value` is finite, neither infinite nor NaN, as Imath's finitef
// tells.
UMBRA_HOST_DEVICE [[nodiscard]] inline bool IsFinite(float value)
    UMBRA_NONBLOCKING {
  return Imath::finitef(value);
}

// Whether `value` lies within [0, 1], both ends included. A NaN does not.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr bool IsWithinUnit(float value)
    UMBRA_NONBLOCKING {
  return value >= 0.0F && value <= 1.0F;
}

}  // namespace umbra::base::math

UMBRA_ASSUME_NONNULL_END
