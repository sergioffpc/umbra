// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The region of a guiding field that a bounce chose, read at the bounce's
// point: the density of a direction there, a direction drawn from it, and the
// density times the cosine with a normal. What a guiding field, a region and
// a lobe are, and how a bounce reads them, belongs to
// include/umbra/render/backend/guiding/guiding_field.h. This file owns how a
// chosen region computes its densities fast, and the product of its lobes
// with the cosine.
//
// The problem. A bounce asks its region for two densities or more: one for
// the light that next event estimation draws, and one for the direction in
// which the path goes on. Each density sums up to 32 lobes, and each lobe
// needs its mean turned toward the point, a square root and two divisions,
// and an exponential. Summed one lobe at a time, with the C library's
// exponential, the densities took about half the time of a guided pass.
//
// The solution. A region turns its lobes' means toward the point once, when
// the bounce chooses it, and keeps them, with the other numbers of each
// lobe's density, one array per number:
//
//   lobe       0     1     2   …   31
//   mean x   0.12  0.80 -0.33  …   0
//   mean y   …
//   κ / 2    …
//   w · c    0.21  0.05  0.40  …   0      past the lobes: 0, which adds nothing
//
// A density then reads eight lobes at a time, in eight separate sums that it
// adds at the end, and the processor works on the eight lobes at once. The
// exponential is umbra's own (FastExp, in
// include/umbra/render/backend/guiding/lanes.h), which the processor computes
// for eight numbers at once, where it cannot call the C library's.
//
// Times the cosine. A bounce may multiply the region's density by the cosine
// of a direction with a normal, and scale the product back to a density
// (TimesCosine). include/umbra/render/backend/integrator/guided_bsdf.h says
// why, and include/umbra/render/backend/guiding/cosine_product.h how.
//
// This is how a CPU device reads a region. A GPU device keeps nothing per
// lobe, and reads the lobes again at each density
// (include/umbra/render/backend/guiding/streamed_region.h). Both call the
// functions of one lobe that this file holds.
//
// The code is single-source (include/umbra/base/core/single_source.h), and
// neither allocates nor waits (docs/adr/0003-no-allocations-on-the-hot-path.md,
// docs/adr/0086-nothing-on-the-hot-path-waits.md).

#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/trigonometry.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/uniform_number.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/guiding/cosine_product.h"
#include "umbra/render/backend/guiding/field_layout.h"
#include "umbra/render/backend/guiding/lanes.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::guiding {

// A lobe of a region: a bump of directions around its mean
// (include/umbra/render/backend/guiding/guiding_field.h).
struct Lobe {
  // Toward the middle of the lobe, seen from the region's pivot.
  base::math::Directionf<base::math::World> mean;
  // Its share of the region's bounces.
  density::Probability weight;
  // κ, its width: 0 for the whole sphere, larger for narrower. It has no unit.
  float kappa = 0;
  // c, its density toward its mean: κ / (2π (1 − e^(−2κ))), or 1/(4π) when κ
  // is 0.
  density::SolidAngleDensity<base::math::World> peak;
  // 1 − e^(−2κ), which drawing a direction needs. It is kept whole, since
  // e^(−2κ) is close to 1 for a wide lobe, and 1 minus it would lose most of
  // its digits.
  float spread = 0;
  // From the pivot to where the light comes from. The mean turns toward the
  // point only when the distance is above 0 and finite.
  base::quantity::Meters<float> distance;
};

// A direction drawn from a region, and its density there.
struct FieldSample {
  // The direction drawn.
  base::math::Directionf<base::math::World> direction;
  // Its density, which Density gives for it.
  density::SolidAngleDensity<base::math::World> density;
};

namespace guiding_internal {

// The shortest length that Open PGL turns by: a point this close to the pivot
// is the pivot, and a turned mean this short keeps its direction.
inline constexpr float kShortest = std::numeric_limits<float>::epsilon();

// The most lobes of a region, as a size.
inline constexpr std::size_t kMostLobeSlots = kMostLobes.Value();

static_assert(kMostLobeSlots % kLanes == 0,
              "a region's lobes fill whole groups of kLanes");

// Whether the lobes of a region of pivot `to_pivot` away from the point turn
// toward it, in a field whose lobes turn as `parallax` says: not when the
// point is the pivot.
UMBRA_HOST_DEVICE [[nodiscard]] inline bool IsTurned(
    Parallax parallax,
    const base::math::Vectorf<base::math::World>& to_pivot) UMBRA_NONBLOCKING {
  return parallax == Parallax::kTurned &&
         base::math::Length(to_pivot) >= kShortest;
}

// The mean of `lobe` turned toward the point, from which the pivot lies at
// `to_pivot` (see guiding_field.h). A lobe whose distance is not above 0 and
// finite keeps its mean, and so does one whose turned mean is too short to
// have a direction.
UMBRA_HOST_DEVICE [[nodiscard]] inline base::math::Directionf<base::math::World>
TurnedMean(const Lobe& lobe,
           const base::math::Vectorf<base::math::World>& to_pivot)
    UMBRA_NONBLOCKING {
  if (!(lobe.distance.Value() > 0.0F) ||
      !base::math::IsFinite(lobe.distance.Value())) {
    return lobe.mean;
  }
  const base::math::Normalization<base::math::World, float> turned =
      base::math::Normalized((lobe.distance * lobe.mean) + to_pivot);
  return turned.length > kShortest ? turned.direction : lobe.mean;
}

// The part of `rest` inside the lobe whose weight `weight` starts at `before`,
// the weights laid end to end, stretched back to [0, 1): a uniform number
// again. The division may round the part up to 1, which belongs to no lobe. It
// then counts as the largest float below 1.
UMBRA_HOST_DEVICE [[nodiscard]] inline base::quantity::UniformNumber
StretchedInto(base::quantity::UniformNumber rest, float before,
              float weight) UMBRA_NONBLOCKING {
  return base::quantity::UniformNumber(
      weight > 0.0F
          ? std::fmin(std::fmax((rest.Value() - before) / weight, 0.0F),
                      base::quantity::kLargestUniformNumber.Value())
          : 0.0F);
}

// cos θ of a direction drawn with `uniform` from a lobe of κ / 2 `half_kappa`
// and spread `spread`, by inversion (see guiding_field.h). ln(1 + x) is taken
// by log1p, which keeps its precision for the small x of a wide lobe.
UMBRA_HOST_DEVICE [[nodiscard]] inline float DrawnCosine(
    float half_kappa, float spread,
    base::quantity::UniformNumber uniform) UMBRA_NONBLOCKING {
  const float kappa = 2.0F * half_kappa;
  if (kappa == 0.0F) {
    return 1.0F - (2.0F * uniform.Value());
  }
  const float cosine = 1.0F + (std::log1p(-spread * uniform.Value()) / kappa);
  return std::fmin(std::fmax(cosine, -1.0F), 1.0F);
}

// d², the square of the gap between the tips of `direction` and of
// `mean`, drawn from one point (see guiding_field.h).
UMBRA_HOST_DEVICE [[nodiscard]] inline float SquaredGap(
    const base::math::Directionf<base::math::World>& direction,
    const base::math::Vectorf<base::math::World>& mean) UMBRA_NONBLOCKING {
  const base::math::Vectorf<base::math::World> gap =
      direction.AsVector() - mean;
  return base::math::Dot(gap, gap);
}

// The density per steradian toward `direction` of `lobe`, its weight
// included: w c e^(κ (cos θ − 1)), with cos θ − 1 taken as −d²/2 (see
// guiding_field.h).
UMBRA_HOST_DEVICE [[nodiscard]] inline float WeightedDensity(
    const base::math::Directionf<base::math::World>& direction,
    const LobeNumbers& lobe) UMBRA_NONBLOCKING {
  return lobe.weighted_peak *
         FastExp(-lobe.half_kappa * SquaredGap(direction, lobe.mean));
}

// The direction at cos θ `cosine` from `mean`, and at the angle `around`
// about it.
UMBRA_HOST_DEVICE [[nodiscard]] inline base::math::Directionf<base::math::World>
DirectionAbout(const base::math::Vectorf<base::math::World>& mean, float cosine,
               base::quantity::Radians<float> around) UMBRA_NONBLOCKING {
  const float sine = std::sqrt(std::fmax(0.0F, 1.0F - (cosine * cosine)));
  return base::math::AboutAxis(
      mean, base::math::Vectorf<base::math::World>(
                sine * base::math::Cos(around), sine * base::math::Sin(around),
                cosine));
}

}  // namespace guiding_internal

// The region a bounce chose, read at its point. A bounce keeps it for its
// direction and for every density it needs (see guiding_field.h). It holds
// the lobes' means turned toward the point, and the numbers of each lobe's
// density, one array per number, so that a density reads eight lobes at once
// (see the file's description).
class ChosenRegion {
 public:
  // The region of `lobes`, of pivot `pivot`, read at `point`, in a field
  // whose lobes turn as `parallax` says. `lobes` holds at least one lobe and
  // at most kMostLobes, and outlives the choice.
  UMBRA_HOST_DEVICE ChosenRegion(
      std::span<const Lobe> lobes,
      const base::math::Pointf<base::math::World>& pivot,
      const base::math::Pointf<base::math::World>& point,
      Parallax parallax) UMBRA_NONBLOCKING : lobes_(lobes) {
    UMBRA_EXPECTS(!lobes.empty(), "a region without lobes is never chosen");
    UMBRA_EXPECTS(lobes.size() <= guiding_internal::kMostLobeSlots,
                  "FieldArrays refuses a region of more than 32 lobes");
    const base::math::Vectorf<base::math::World> to_pivot = pivot - point;
    const bool turns = guiding_internal::IsTurned(parallax, to_pivot);
    LobeIndex slot;
    for (const Lobe& lobe : lobes) {
      const base::math::Directionf<base::math::World> mean =
          turns ? guiding_internal::TurnedMean(lobe, to_pivot) : lobe.mean;
      Slot(mean_x_, slot) = mean.x();
      Slot(mean_y_, slot) = mean.y();
      Slot(mean_z_, slot) = mean.z();
      Slot(half_kappa_, slot) = 0.5F * lobe.kappa;
      Slot(weighted_peak_, slot) = lobe.weight.Value() * lobe.peak.Value();
      Slot(weight_, slot) = lobe.weight.Value();
      Slot(spread_, slot) = lobe.spread;
      ++slot;
    }
  }

  // The density per steradian with which Sample draws `direction`: the sum
  // over the lobes of weight × c × e^(κ (cos θ − 1)), eight lobes at a time
  // (see the file's description).
  UMBRA_HOST_DEVICE [[nodiscard]] density::SolidAngleDensity<base::math::World>
  Density(const base::math::Directionf<base::math::World>& direction) const
      UMBRA_NONBLOCKING {
    std::array<float, guiding_internal::kLanes> sums{};
    for (LobeIndex first; first.Position() < lobes_.size();
         first += LobeCount(guiding_internal::kLanes)) {
      AddLanes(direction, first, sums);
    }
    float sum = 0.0F;
    for (const float lane : sums) {
      sum += lane;
    }
    return density::SolidAngleDensity<base::math::World>(sum);
  }

  // Draws a direction with `uniform`, as guiding_field.h says, and
  // gives its density.
  UMBRA_HOST_DEVICE [[nodiscard]] FieldSample Sample(
      const base::math::Point2f<base::math::UnitSquare>& uniform) const
      UMBRA_NONBLOCKING {
    UMBRA_EXPECTS(base::math::IsWithinUnit(uniform),
                  "the sampler draws its numbers from the unit square");
    base::quantity::UniformNumber rest = base::math::UniformY(uniform);
    const LobeIndex chosen = ChooseLobe(rest);
    const base::math::Directionf<base::math::World> direction =
        guiding_internal::DirectionAbout(
            base::math::Vectorf<base::math::World>(Slot(mean_x_, chosen),
                                                   Slot(mean_y_, chosen),
                                                   Slot(mean_z_, chosen)),
            guiding_internal::DrawnCosine(Slot(half_kappa_, chosen),
                                          Slot(spread_, chosen),
                                          base::math::UniformX(uniform)),
            base::quantity::Radians<float>(2.0F * std::numbers::pi_v<float> *
                                           rest.Value()));
    return {.direction = direction, .density = Density(direction)};
  }

  // Multiplies the density by the cosine of a direction with `normal`, and
  // scales the product back to a density (see the file's description). It
  // takes eight lobes at a time, as Density does. Each product's weight is
  // at least e^(−2 × 2.18853) times its lobe's, so the weights add up to more
  // than 0.
  UMBRA_HOST_DEVICE void TimesCosine(
      const base::math::Directionf<base::math::World>& normal)
      UMBRA_NONBLOCKING {
    float sum = 0.0F;
    LobeIndex groups;
    for (; groups.Position() < lobes_.size();
         groups += LobeCount(guiding_internal::kLanes)) {
      sum += MultiplyLanes(normal, groups);
    }
    UMBRA_ENSURES(sum > 0.0F && base::math::IsFinite(sum),
                  "a region's weights add up to 1, and its products' to more "
                  "than 0");
    // Every place of the groups taken, past the lobes too, where the weight
    // is 0, so that weighted_peak_ is 0 there again.
    const float scale = 1.0F / sum;
    for (LobeIndex slot; slot < groups; ++slot) {
      Slot(weight_, slot) *= scale;
      Slot(weighted_peak_, slot) *= Slot(weight_, slot);
    }
  }

  // The lobes of the region, for a caller that looks at them.
  UMBRA_HOST_DEVICE [[nodiscard]] std::span<const Lobe> lobes() const
      UMBRA_NONBLOCKING {
    return lobes_;
  }

 private:
  // One number of each lobe, by the lobe's place in the region. The places
  // past the region's lobes hold 0, and add nothing to a density.
  using Slots = std::array<float, guiding_internal::kMostLobeSlots>;

  // The number of `slots` for the lobe `slot`.
  UMBRA_HOST_DEVICE [[nodiscard]] static float& Slot(
      Slots& slots, LobeIndex slot) UMBRA_NONBLOCKING {
    return std::span<float>(slots).subspan(slot.Position(), 1).front();
  }

  // See the other Slot.
  UMBRA_HOST_DEVICE [[nodiscard]] static float Slot(
      const Slots& slots, LobeIndex slot) UMBRA_NONBLOCKING {
    return std::span<const float>(slots).subspan(slot.Position(), 1).front();
  }

  // Adds to `sums` the densities toward `direction` of the kLanes lobes from
  // `first`, one lobe to each sum. cos θ − 1 is −d²/2, as
  // guiding_field.h says.
  UMBRA_HOST_DEVICE void AddLanes(
      const base::math::Directionf<base::math::World>& direction,
      LobeIndex first, std::array<float, guiding_internal::kLanes>& sums) const
      UMBRA_NONBLOCKING {
    const auto lanes = [first](const Slots& slots) {
      return std::span<const float>(slots).subspan(first.Position(),
                                                   guiding_internal::kLanes);
    };
    const std::span<const float> mean_xs = lanes(mean_x_);
    const std::span<const float> mean_ys = lanes(mean_y_);
    const std::span<const float> mean_zs = lanes(mean_z_);
    const std::span<const float> kappas = lanes(half_kappa_);
    const std::span<const float> peaks = lanes(weighted_peak_);
    const std::span<float> into(sums);
    for (std::size_t lane = 0; lane < guiding_internal::kLanes; ++lane) {
      into.subspan(lane, 1).front() += guiding_internal::WeightedDensity(
          direction, {
                         .mean = base::math::Vectorf<base::math::World>(
                             mean_xs.subspan(lane, 1).front(),
                             mean_ys.subspan(lane, 1).front(),
                             mean_zs.subspan(lane, 1).front()),
                         .half_kappa = kappas.subspan(lane, 1).front(),
                         .weighted_peak = peaks.subspan(lane, 1).front(),
                     });
    }
  }

  // The lobe that `rest` falls in, the weights laid end to end. The last
  // lobe takes what rounding leaves past the others. `rest` becomes its part
  // inside that lobe, stretched back to [0, 1).
  UMBRA_HOST_DEVICE [[nodiscard]] LobeIndex ChooseLobe(
      base::quantity::UniformNumber& rest) const UMBRA_NONBLOCKING {
    LobeIndex chosen(static_cast<std::uint32_t>(lobes_.size() - 1));
    float before = 0.0F;
    for (LobeIndex place; place < chosen; ++place) {
      const float after = before + Slot(weight_, place);
      if (after > rest.Value()) {
        chosen = place;
        break;
      }
      before = after;
    }
    rest = guiding_internal::StretchedInto(rest, before, Slot(weight_, chosen));
    return chosen;
  }

  // Makes the kLanes lobes from `first` their products with the cosine with
  // `normal` (see the file's description), and gives the sum of their
  // weights. Their weights are not yet scaled to add up to 1, and
  // weighted_peak_ holds their peaks c alone. A place past the region's lobes
  // weighs 0, and its product weighs 0 too.
  UMBRA_HOST_DEVICE [[nodiscard]] float MultiplyLanes(
      const base::math::Directionf<base::math::World>& normal,
      LobeIndex first) UMBRA_NONBLOCKING {
    const guiding_internal::LaneLobes lobes{
        .mean_x = LanesOf(mean_x_, first),
        .mean_y = LanesOf(mean_y_, first),
        .mean_z = LanesOf(mean_z_, first),
        .half_kappa = LanesOf(half_kappa_, first),
        .weighted_peak = LanesOf(weighted_peak_, first),
    };
    guiding_internal::LaneProducts into;
    guiding_internal::ProductMeans(lobes, normal, into);
    guiding_internal::ProductPeaks(into);
    guiding_internal::ProductWeights(lobes, normal, into);
    SetLanes(mean_x_, first, into.mean_x);
    SetLanes(mean_y_, first, into.mean_y);
    SetLanes(mean_z_, first, into.mean_z);
    SetLanes(half_kappa_, first, into.half_kappa);
    SetLanes(spread_, first, into.spread);
    SetLanes(weighted_peak_, first, into.peak);
    SetLanes(weight_, first, into.weight);
    float sum = 0.0F;
    for (const float weight : into.weight) {
      sum += weight;
    }
    return sum;
  }

  // A copy of the kLanes numbers of `slots` from `first`.
  UMBRA_HOST_DEVICE [[nodiscard]] static guiding_internal::Lanes LanesOf(
      const Slots& slots, LobeIndex first) UMBRA_NONBLOCKING {
    const std::span<const float> from = std::span<const float>(slots).subspan(
        first.Position(), guiding_internal::kLanes);
    guiding_internal::Lanes lanes{};
    for (std::size_t lane = 0; lane < guiding_internal::kLanes; ++lane) {
      guiding_internal::SetLane(lanes, lane, from.subspan(lane, 1).front());
    }
    return lanes;
  }

  // Puts `lanes` into the kLanes numbers of `slots` from `first`.
  UMBRA_HOST_DEVICE static void SetLanes(Slots& slots, LobeIndex first,
                                         const guiding_internal::Lanes& lanes)
      UMBRA_NONBLOCKING {
    const std::span<float> into = std::span<float>(slots).subspan(
        first.Position(), guiding_internal::kLanes);
    for (std::size_t lane = 0; lane < guiding_internal::kLanes; ++lane) {
      into.subspan(lane, 1).front() = guiding_internal::LaneOf(lanes, lane);
    }
  }

  // The region's lobes.
  std::span<const Lobe> lobes_;
  // The x of each lobe's mean, turned toward the point.
  Slots mean_x_{};
  // The y of each lobe's mean, turned toward the point.
  Slots mean_y_{};
  // The z of each lobe's mean, turned toward the point.
  Slots mean_z_{};
  // κ / 2 of each lobe.
  Slots half_kappa_{};
  // The weight times the peak c of each lobe.
  Slots weighted_peak_{};
  // The weight of each lobe: its share of the region's draws.
  Slots weight_{};
  // 1 − e^(−2κ) of each lobe, which drawing a direction needs.
  Slots spread_{};
};

}  // namespace umbra::render::backend::guiding

UMBRA_ASSUME_NONNULL_END
