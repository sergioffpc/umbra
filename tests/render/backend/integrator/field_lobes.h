// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Lobes of a guiding field written by hand, for the tests of a guided bounce
// (include/umbra/render/backend/integrator/guided_bsdf.h). What a lobe is, and
// its peak and spread, belong to
// include/umbra/render/backend/guiding/guiding_field.h.

#pragma once

#include <cmath>
#include <limits>
#include <numbers>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/guiding/guiding_field.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator::testing {

// The lobe toward `mean`, of width `kappa` and weight `weight`, that turns
// toward no point. Its peak and spread are those that its κ gives.
inline guiding::Lobe LobeOf(
    const base::math::Directionf<base::math::World>& mean, float kappa,
    float weight) {
  const auto wide = static_cast<double>(kappa);
  const double spread = -std::expm1(-2.0 * wide);
  const double peak = kappa == 0.0F ? 1.0 / (4.0 * std::numbers::pi)
                                    : wide / (2.0 * std::numbers::pi * spread);
  return {
      .mean = mean,
      .weight = density::Probability(weight),
      .kappa = kappa,
      .peak = density::SolidAngleDensity<base::math::World>(
          static_cast<float>(peak)),
      .spread = static_cast<float>(spread),
      .distance =
          base::quantity::Meters<float>(std::numeric_limits<float>::infinity()),
  };
}

}  // namespace umbra::render::backend::integrator::testing

UMBRA_ASSUME_NONNULL_END
