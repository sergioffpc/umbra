// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The region of a guiding field that a bounce chose, as a GPU device reads it:
// lobe by lobe, from the field's own lobes, each time it needs them. It
// answers as a ChosenRegion does
// (include/umbra/render/backend/guiding/chosen_region.h), with the same math,
// and keeps almost nothing of its own.
//
// The problem. A ChosenRegion turns its lobes once, and keeps seven numbers of
// each of its 32 places, about 900 bytes. A CPU keeps them in its fastest
// cache. A GPU runs about 140,000 threads at once, and the 900 bytes of each
// lie in its local memory, which is the GPU's main memory: 120 MB in all, more
// than its caches hold. A density reads the places by a number known only as
// it runs, so the compiler also puts the whole guided BSDF that holds the
// region in that memory, and every read of the BSDF waits for it. A guided
// pass that keeps its regions so costs a GPU several times as much as an
// unguided one, with the same rays.
//
// The solution. The region keeps where its pivot lies from the point, the
// normal of the cosine and one scale. At each density, and at each draw, it
// reads each lobe from the field's array, and computes again what a
// ChosenRegion keeps: the mean turned toward the point, and the product with
// the cosine. Threads that bounce near each other read the same lobes, which
// the GPU's caches share. The arithmetic costs far less than the memory it
// saves.
//
//   ChosenRegion                  StreamedRegion
//   ┌────────────────────┐        ┌─────────────┐
//   │ 7 numbers × 32     │        │ pivot,      │   reads the field's lobes
//   │ places, per thread │        │ normal,     │──▶ again at each density
//   └────────────────────┘        │ scale       │
//                                 └─────────────┘
//
// It sums its lobes one at a time, in another order than a ChosenRegion,
// which sums eight at a time. So the two differ by the rounding of the sums.
//
// The code is single-source (include/umbra/base/core/single_source.h), and
// neither allocates nor waits (docs/adr/0003-no-allocations-on-the-hot-path.md,
// docs/adr/0086-nothing-on-the-hot-path-waits.md).

#pragma once

#include <cstddef>
#include <numbers>
#include <optional>
#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/uniform_number.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/guiding/chosen_region.h"
#include "umbra/render/backend/guiding/cosine_product.h"
#include "umbra/render/backend/guiding/field_layout.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::guiding {

// The region that a bounce chose, read at its point, lobe by lobe (see the
// file's description). Density, Sample and TimesCosine answer as a
// ChosenRegion's do.
class StreamedRegion {
 public:
  // The region of `lobes`, of pivot `pivot`, read at `point`, in a field
  // whose lobes turn as `parallax` says. `lobes` holds at least one lobe and
  // at most kMostLobes, and outlives the choice.
  UMBRA_HOST_DEVICE StreamedRegion(
      std::span<const Lobe> lobes,
      const base::math::Pointf<base::math::World>& pivot,
      const base::math::Pointf<base::math::World>& point,
      Parallax parallax) UMBRA_NONBLOCKING : lobes_(lobes),
                                             to_pivot_(pivot - point) {
    UMBRA_EXPECTS(!lobes.empty(), "a region without lobes is never chosen");
    UMBRA_EXPECTS(lobes.size() <= kMostLobes.Value(),
                  "FieldArrays refuses a region of more than 32 lobes");
    parallax_ = guiding_internal::IsTurned(parallax, to_pivot_)
                    ? Parallax::kTurned
                    : Parallax::kFixed;
  }

  // The density per steradian with which Sample draws `direction`: the sum
  // over the lobes of weight × c × e^(κ (cos θ − 1)).
  UMBRA_HOST_DEVICE [[nodiscard]] density::SolidAngleDensity<base::math::World>
  Density(const base::math::Directionf<base::math::World>& direction) const
      UMBRA_NONBLOCKING {
    float sum = 0.0F;
    for (const Lobe& lobe : lobes_) {
      sum += DensityOf(lobe, direction);
    }
    return density::SolidAngleDensity<base::math::World>(sum);
  }

  // Draws a direction with `uniform`, as guiding_field.h says, and gives its
  // density.
  UMBRA_HOST_DEVICE [[nodiscard]] FieldSample Sample(
      const base::math::Point2f<base::math::UnitSquare>& uniform) const
      UMBRA_NONBLOCKING {
    UMBRA_EXPECTS(base::math::IsWithinUnit(uniform),
                  "the sampler draws its numbers from the unit square");
    base::quantity::UniformNumber rest = base::math::UniformY(uniform);
    const ReadLobe chosen = ChooseLobe(rest);
    const base::math::Directionf<base::math::World> direction =
        guiding_internal::DirectionAbout(
            chosen.numbers.mean,
            guiding_internal::DrawnCosine(chosen.numbers.half_kappa,
                                          chosen.spread,
                                          base::math::UniformX(uniform)),
            base::quantity::Radians<float>(2.0F * std::numbers::pi_v<float> *
                                           rest.Value()));
    return {.direction = direction, .density = Density(direction)};
  }

  // Multiplies the density by the cosine of a direction with `normal`, and
  // scales the product back to a density, as ChosenRegion::TimesCosine does.
  // It sums the products' weights once, for the scale.
  UMBRA_HOST_DEVICE void TimesCosine(
      const base::math::Directionf<base::math::World>& normal)
      UMBRA_NONBLOCKING {
    UMBRA_EXPECTS(!normal_.has_value(),
                  "a bounce multiplies its region by one cosine");
    normal_ = normal;
    float sum = 0.0F;
    for (const Lobe& lobe : lobes_) {
      sum += Read(lobe).weight;
    }
    UMBRA_ENSURES(sum > 0.0F && base::math::IsFinite(sum),
                  "a region's weights add up to 1, and its products' to more "
                  "than 0");
    scale_ = 1.0F / sum;
  }

 private:
  // A lobe as a density and a draw read it.
  struct ReadLobe {
    // Its numbers: its mean turned toward the point, κ / 2, and its weight
    // times its peak.
    guiding_internal::LobeNumbers numbers;
    // Its weight: its share of the region's draws.
    float weight = 0;
    // 1 − e^(−2κ), which a draw needs.
    float spread = 0;
  };

  // The numbers of `lobe` itself, its mean turned toward the point.
  UMBRA_HOST_DEVICE [[nodiscard]] guiding_internal::LobeNumbers OwnNumbers(
      const Lobe& lobe) const UMBRA_NONBLOCKING {
    const base::math::Directionf<base::math::World> mean =
        parallax_ == Parallax::kTurned
            ? guiding_internal::TurnedMean(lobe, to_pivot_)
            : lobe.mean;
    return {
        .mean = mean.AsVector(),
        .half_kappa = 0.5F * lobe.kappa,
        .weighted_peak = lobe.weight.Value() * lobe.peak.Value(),
    };
  }

  // The density per steradian toward `direction` of `lobe`, its weight
  // included, as Read's numbers give it. Times the cosine, a product's weight
  // is the scale times w c₁ c₂ / c e^E (cosine_product.h), and its density
  // that times c e^(−κ/2 d²). Its peak c cancels, and needs no computing, and
  // the two exponentials are one.
  UMBRA_HOST_DEVICE [[nodiscard]] float DensityOf(
      const Lobe& lobe,
      const base::math::Directionf<base::math::World>& direction) const
      UMBRA_NONBLOCKING {
    const guiding_internal::LobeNumbers own = OwnNumbers(lobe);
    if (!normal_.has_value()) {
      return guiding_internal::WeightedDensity(direction, own);
    }
    const guiding_internal::ProductMean product =
        guiding_internal::ProductMeanOf(own, *normal_);
    return scale_ * own.weighted_peak * guiding_internal::kCosinePeak *
           guiding_internal::FastExp(
               guiding_internal::ProductExponentOf(own, *normal_, product) -
               (product.half_kappa *
                guiding_internal::SquaredGap(direction, product.mean)));
  }

  // `lobe` as the region reads it: the lobe's own numbers, or those of its
  // product with the cosine, its weight scaled.
  UMBRA_HOST_DEVICE [[nodiscard]] ReadLobe Read(const Lobe& lobe) const
      UMBRA_NONBLOCKING {
    const guiding_internal::LobeNumbers own = OwnNumbers(lobe);
    if (!normal_.has_value()) {
      return {
          .numbers = own, .weight = lobe.weight.Value(), .spread = lobe.spread};
    }
    const guiding_internal::ProductMean product =
        guiding_internal::ProductMeanOf(own, *normal_);
    const float kappa = 2.0F * product.half_kappa;
    const float spread = guiding_internal::SpreadOf(kappa);
    const float peak = guiding_internal::PeakOf(kappa, spread);
    const float weight = scale_ * guiding_internal::ProductWeightOf(
                                      own, *normal_, product, peak);
    return {
        .numbers =
            {
                .mean = product.mean,
                .half_kappa = product.half_kappa,
                .weighted_peak = weight * peak,
            },
        .weight = weight,
        .spread = spread,
    };
  }

  // The lobe that `rest` falls in, the weights laid end to end. The last lobe
  // takes what rounding leaves past the others. `rest` becomes its part
  // inside that lobe, stretched back to [0, 1).
  UMBRA_HOST_DEVICE [[nodiscard]] ReadLobe ChooseLobe(
      base::quantity::UniformNumber& rest) const UMBRA_NONBLOCKING {
    float before = 0.0F;
    const std::size_t last = lobes_.size() - 1;
    for (std::size_t place = 0; place < last; ++place) {
      const ReadLobe lobe = Read(lobes_.subspan(place, 1).front());
      if (before + lobe.weight > rest.Value()) {
        rest = guiding_internal::StretchedInto(rest, before, lobe.weight);
        return lobe;
      }
      before += lobe.weight;
    }
    const ReadLobe lobe = Read(lobes_.subspan(last, 1).front());
    rest = guiding_internal::StretchedInto(rest, before, lobe.weight);
    return lobe;
  }

  // The region's lobes, in the field's array.
  std::span<const Lobe> lobes_;
  // From the point to the region's pivot.
  base::math::Vectorf<base::math::World> to_pivot_;
  // Whether the lobes' means turn toward the point.
  Parallax parallax_ = Parallax::kFixed;
  // The normal of the cosine that the lobes stand times, once TimesCosine has
  // given one. None while the lobes stand alone.
  std::optional<base::math::Directionf<base::math::World>> normal_;
  // What scales the products' weights to add up to 1.
  float scale_ = 1.0F;
};

}  // namespace umbra::render::backend::guiding

UMBRA_ASSUME_NONNULL_END
