// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The product of a guiding field's lobes with the cosine of a direction with
// a normal, eight lobes at a time. ChosenRegion::TimesCosine
// (include/umbra/render/backend/guiding/chosen_region.h) multiplies a region's
// density by it, and include/umbra/render/backend/integrator/guided_bsdf.h
// says why a guided bounce asks for it.
//
// The problem. A region's density is a sum of lobes, each of the form
// c e^(κ (cos θ − 1)) about its mean. Times the cosine with a normal, it is
// no longer a sum of lobes, and a bounce can draw from a sum of lobes alone.
//
// The solution. The cosine is not a lobe, but above the surface a lobe about
// the normal of κ = 2.18853 comes close to it, as Open PGL takes it. And the
// product of two lobes is a lobe again. For a lobe of mean μ₁ and width κ₁, and
// one of μ₂ and κ₂, the product's mean μ and width κ are the direction and the
// length of their sum, each mean weighted by its width:
//
//   κ μ = κ₁ μ₁ + κ₂ μ₂
//
//        κ₂ μ₂ ▲
//              │ ╲
//              │  ╲  κ μ, the product
//              │   ╲
//              ●────▶ κ₁ μ₁
//
// Its weight is the old weight times c₁ c₂ / c e^(κ₁ (μ₁·μ − 1) + κ₂ (μ₂·μ −
// 1)), where c₁, c₂ and c are the three lobes' peaks. Each μ₁·μ − 1 is taken
// as −d²/2, as a density takes it (guiding_field.h). The weights of the region
// are then scaled to add up to 1.
//
// Each step is a function of one lobe: first the mean and width, then the
// peak, then the weight. A CPU device's ChosenRegion takes them eight lobes
// at a time, step by step, which the processor computes for the eight at once
// (include/umbra/render/backend/guiding/lanes.h). A GPU device's
// StreamedRegion takes them one lobe at a time
// (include/umbra/render/backend/guiding/streamed_region.h).
//
// The code is single-source (include/umbra/base/core/single_source.h), and
// neither allocates nor waits (docs/adr/0003-no-allocations-on-the-hot-path.md,
// docs/adr/0086-nothing-on-the-hot-path-waits.md).
//
// Sources:
// - Sebastian Herholz, Oskar Elek, Jiří Vorba, Hendrik Lensch and Jaroslav
//   Křivánek, "Product Importance Sampling for Light Transport Path Guiding",
//   Computer Graphics Forum 35(4), 2016: the product of two lobes.

#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/render/backend/guiding/lanes.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::guiding::guiding_internal {

// κ of the lobe that stands for the cosine with a normal, Open PGL's: the
// lobe about the normal that comes closest to the cosine over the directions
// above the surface.
inline constexpr float kCosineKappa = 2.18853F;

// c of that lobe: κ / (2π (1 − e^(−2κ))).
inline constexpr float kCosinePeak = 0.35274665F;

// c of a lobe of κ 0, which covers the whole sphere evenly: 1 / (4π).
inline constexpr float kWholeSpherePeak = 0.25F * std::numbers::inv_pi_v<float>;

// Below this κ, a product of lobes has no mean, as in Open PGL, and covers
// the whole sphere evenly.
inline constexpr float kShortestKappa = 1e-3F;

// 1 − e^(−2κ) of a lobe of width `kappa`, at least 0. For a small κ, 1 minus
// e^(−2κ) would lose most of its digits, so it is taken there as the first
// terms of its series: x (1 − x/2 (1 − x/3 (1 − x/4))), with x = 2κ, good to
// a few parts in a million below x = 1/8.
UMBRA_HOST_DEVICE [[nodiscard]] inline float SpreadOf(float kappa)
    UMBRA_NONBLOCKING {
  constexpr float kSeriesBelow = 0.125F;
  const float twice = 2.0F * kappa;
  const float series =
      twice * (1.0F - (0.5F * twice *
                       (1.0F - (twice / 3.0F * (1.0F - (0.25F * twice))))));
  return twice < kSeriesBelow ? series : 1.0F - FastExp(-twice);
}

// The numbers of one lobe that its product with the cosine needs.
struct LobeNumbers {
  // Its mean, a vector of length 1.
  base::math::Vectorf<base::math::World> mean;
  // κ / 2.
  float half_kappa = 0;
  // Its weight times its peak c.
  float weighted_peak = 0;
};

// The mean and κ / 2 of a product of two lobes.
struct ProductMean {
  // The mean, a vector of length 1.
  base::math::Vectorf<base::math::World> mean;
  // κ / 2.
  float half_kappa = 0;
};

// The mean and κ / 2 of the product of `lobe` with the lobe that stands for
// the cosine with `normal`: the direction and half the length of κ₁ μ₁ + κ₂ μ₂
// (see the file's description). A product shorter than kShortestKappa keeps
// the lobe's mean, with κ 0.
UMBRA_HOST_DEVICE [[nodiscard]] inline ProductMean ProductMeanOf(
    const LobeNumbers& lobe,
    const base::math::Directionf<base::math::World>& normal) UMBRA_NONBLOCKING {
  const float kappa = 2.0F * lobe.half_kappa;
  const base::math::Vectorf<base::math::World> sum =
      (kappa * lobe.mean) + (kCosineKappa * normal.AsVector());
  const float length = std::sqrt(base::math::Dot(sum, sum));
  // 1 where the product has a mean, and 0 where it keeps the lobe's.
  const float kept = length > kShortestKappa ? 1.0F : 0.0F;
  const float scale = kept / std::fmax(length, kShortestKappa);
  return {
      .mean = (scale * sum) + ((1.0F - kept) * lobe.mean),
      .half_kappa = 0.5F * kept * length,
  };
}

// The peak c of a lobe of width `kappa` and spread `spread`, 1 − e^(−2κ):
// κ / (2π (1 − e^(−2κ))), or 1/(4π) when κ is 0.
UMBRA_HOST_DEVICE [[nodiscard]] inline float PeakOf(float kappa, float spread)
    UMBRA_NONBLOCKING {
  return kappa > 0.0F ? kappa / (2.0F * std::numbers::pi_v<float> * spread)
                      : kWholeSpherePeak;
}

// The exponent of the weight of the product of `lobe` with the cosine's lobe
// about `normal`, whose mean is `product`: κ₁ (μ₁·μ − 1) + κ₂ (μ₂·μ − 1), each
// μᵢ·μ − 1 taken as −d²/2 (see the file's description).
UMBRA_HOST_DEVICE [[nodiscard]] inline float ProductExponentOf(
    const LobeNumbers& lobe,
    const base::math::Directionf<base::math::World>& normal,
    const ProductMean& product) UMBRA_NONBLOCKING {
  const base::math::Vectorf<base::math::World> from_lobe =
      lobe.mean - product.mean;
  const base::math::Vectorf<base::math::World> from_normal =
      normal.AsVector() - product.mean;
  return (-lobe.half_kappa * base::math::Dot(from_lobe, from_lobe)) -
         (0.5F * kCosineKappa * base::math::Dot(from_normal, from_normal));
}

// The weight of the product of `lobe` with the cosine's lobe about `normal`,
// before the weights of the region are scaled to add up to 1: the lobe's
// weight times c₁ c₂ / c e^(exponent), where `product` is the product's mean
// and `peak` its peak c.
UMBRA_HOST_DEVICE [[nodiscard]] inline float ProductWeightOf(
    const LobeNumbers& lobe,
    const base::math::Directionf<base::math::World>& normal,
    const ProductMean& product, float peak) UMBRA_NONBLOCKING {
  return lobe.weighted_peak * kCosinePeak / peak *
         FastExp(ProductExponentOf(lobe, normal, product));
}

// The numbers of kLanes lobes, one array per number. They are copies, which
// the processor knows to overlap nothing else, so that it computes the kLanes
// lobes at once.
struct LaneLobes {
  // The x of each mean.
  Lanes mean_x{};
  // The y of each mean.
  Lanes mean_y{};
  // The z of each mean.
  Lanes mean_z{};
  // κ / 2 of each lobe.
  Lanes half_kappa{};
  // The weight times the peak c of each lobe.
  Lanes weighted_peak{};
};

// The products of kLanes lobes with the cosine, one array per number.
struct LaneProducts {
  // The x of each product's mean.
  Lanes mean_x{};
  // The y of each product's mean.
  Lanes mean_y{};
  // The z of each product's mean.
  Lanes mean_z{};
  // κ / 2 of each product.
  Lanes half_kappa{};
  // 1 − e^(−2κ) of each product.
  Lanes spread{};
  // The peak c of each product.
  Lanes peak{};
  // The weight of each product, before the weights are scaled.
  Lanes weight{};
};

// The numbers of the lobe at `lane` of `lobes`.
UMBRA_HOST_DEVICE [[nodiscard]] inline LobeNumbers NumbersAt(
    const LaneLobes& lobes, std::size_t lane) UMBRA_NONBLOCKING {
  return {
      .mean = base::math::Vectorf<base::math::World>(
          LaneOf(lobes.mean_x, lane), LaneOf(lobes.mean_y, lane),
          LaneOf(lobes.mean_z, lane)),
      .half_kappa = LaneOf(lobes.half_kappa, lane),
      .weighted_peak = LaneOf(lobes.weighted_peak, lane),
  };
}

// The mean of the product at `lane` of `into`.
UMBRA_HOST_DEVICE [[nodiscard]] inline ProductMean MeanAt(
    const LaneProducts& into, std::size_t lane) UMBRA_NONBLOCKING {
  return {
      .mean = base::math::Vectorf<base::math::World>(LaneOf(into.mean_x, lane),
                                                     LaneOf(into.mean_y, lane),
                                                     LaneOf(into.mean_z, lane)),
      .half_kappa = LaneOf(into.half_kappa, lane),
  };
}

// Puts into `into` the mean and κ / 2 of the product of each lobe of `lobes`
// with the lobe that stands for the cosine with `normal` (ProductMeanOf).
UMBRA_HOST_DEVICE inline void ProductMeans(
    const LaneLobes& lobes,
    const base::math::Directionf<base::math::World>& normal,
    LaneProducts& into) UMBRA_NONBLOCKING {
  for (std::size_t lane = 0; lane < kLanes; ++lane) {
    const ProductMean product = ProductMeanOf(NumbersAt(lobes, lane), normal);
    SetLane(into.mean_x, lane, product.mean.x());
    SetLane(into.mean_y, lane, product.mean.y());
    SetLane(into.mean_z, lane, product.mean.z());
    SetLane(into.half_kappa, lane, product.half_kappa);
  }
}

// Puts into `into` the spread 1 − e^(−2κ) and the peak c of each product,
// from its κ / 2, which ProductMeans put there.
UMBRA_HOST_DEVICE inline void ProductPeaks(LaneProducts& into)
    UMBRA_NONBLOCKING {
  for (std::size_t lane = 0; lane < kLanes; ++lane) {
    const float kappa = 2.0F * LaneOf(into.half_kappa, lane);
    const float spread = SpreadOf(kappa);
    SetLane(into.spread, lane, spread);
    SetLane(into.peak, lane, PeakOf(kappa, spread));
  }
}

// Puts into `into` the weight of each product, before the weights are scaled
// to add up to 1 (ProductWeightOf).
UMBRA_HOST_DEVICE inline void ProductWeights(
    const LaneLobes& lobes,
    const base::math::Directionf<base::math::World>& normal,
    LaneProducts& into) UMBRA_NONBLOCKING {
  for (std::size_t lane = 0; lane < kLanes; ++lane) {
    SetLane(into.weight, lane,
            ProductWeightOf(NumbersAt(lobes, lane), normal, MeanAt(into, lane),
                            LaneOf(into.peak, lane)));
  }
}

}  // namespace umbra::render::backend::guiding::guiding_internal

UMBRA_ASSUME_NONNULL_END
