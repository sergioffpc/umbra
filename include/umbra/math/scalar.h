// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The functions of one number: the linear interpolation, the clamp and the
// finiteness test, which forward to Imath's
// (docs/adr/0067-the-rest-of-imath-carries-its-space.md), so that no module
// but this one names Imath, and the test of a number within [0, 1], where
// uniform numbers lie. Single-source, and never allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md).

#pragma once

#include <Imath/ImathFun.h>

#include <type_traits>

#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::math {

// The number `fraction` of the way from `start` to `end`:
// (1 − fraction) start + fraction end, as Imath's lerp gives it.
template <typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr T Lerp(
    T start, std::type_identity_t<T> end,
    std::type_identity_t<T> fraction) UMBRA_NONBLOCKING {
  return Imath::lerp(start, end, fraction);
}

// `value` within [`low`, `high`]: `low` below it, `high` above it, as
// Imath's clamp gives it. A NaN is neither below nor above, and stays NaN.
template <typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr T Clamp(
    T value, std::type_identity_t<T> low,
    std::type_identity_t<T> high) UMBRA_NONBLOCKING {
  return Imath::clamp(value, low, high);
}

// Whether `value` is finite: neither infinite nor NaN, as Imath's finitef
// tells it.
UMBRA_HOST_DEVICE [[nodiscard]] inline bool IsFinite(float value)
    UMBRA_NONBLOCKING {
  return Imath::finitef(value);
}

// Whether `value` lies within [0, 1], both included; a NaN does not.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr bool IsWithinUnit(float value)
    UMBRA_NONBLOCKING {
  return value >= 0.0F && value <= 1.0F;
}

}  // namespace umbra::math

UMBRA_ASSUME_NONNULL_END
