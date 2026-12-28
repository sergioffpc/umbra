// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The region of a guiding field that a bounce chose, read at the bounce's
// point: the density of a direction there, and a direction drawn from it.
// What a guiding field, a region and a lobe are, and how a bounce reads them,
// belongs to include/umbra/render/backend/guiding/guiding_field.h. This file
// owns how a chosen region computes its densities fast.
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
// exponential is umbra's own (FastExp): every step of it is a multiplication,
// an addition, a rounding down or a choice, which the processor also computes
// for eight numbers at once, where it cannot call the C library's.
//
// The code is single-source (include/umbra/base/core/single_source.h), and
// neither allocates nor waits (docs/adr/0003-no-allocations-on-the-hot-path.md,
// docs/adr/0086-nothing-on-the-hot-path-waits.md).
//
// Sources:
// - Jean-Michel Muller, "Elementary Functions: Algorithms and
//   Implementation", 3rd edition, Birkhäuser, 2016: the exponential by a power
//   of 2 and a polynomial.

#pragma once

#include <array>
#include <bit>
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
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/guiding/field_layout.h"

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

// How many lobes a density sums at once: eight floats fill one AVX register of
// x86-64, and two NEON registers of arm64.
inline constexpr std::size_t kLanes = 8;

// The most lobes of a region, as a size.
inline constexpr std::size_t kMostLobeSlots = kMostLobes.Value();

static_assert(kMostLobeSlots % kLanes == 0,
              "a region's lobes fill whole groups of kLanes");

// e^x of `exponent`, x, which is at most 0: a density needs e^(−κ d²/2).
// Below −87, where e^x leaves the floats that keep their full precision, the
// result is 0.
//
// It splits x into a whole number k of halvings and a rest r: x = k ln 2 + r,
// with k = ⌊x / ln 2⌋ and r in [0, ln 2). Then e^x = 2^k e^r. 2^k is the float
// whose exponent bits hold k, and e^r is a polynomial of degree 7 in r, which
// matches it on [0, ln 2) to the precision of a float.
UMBRA_HOST_DEVICE [[nodiscard]] inline float FastExp(float exponent)
    UMBRA_NONBLOCKING {
  constexpr float kSmallest = -87.0F;
  // The polynomial's coefficients, from the highest power of r down.
  constexpr std::array<float, 8> kTerms = {
      2.7555381529964506626129150390625e-4F,
      1.304379315115511417388916015625e-3F,
      8.378830738365650177001953125e-3F,
      4.16539050638675689697265625e-2F,
      0.166668415069580078125F,
      0.4999999105930328369140625F,
      1.0F,
      1.0F,
  };
  const float clamped = std::fmax(exponent, kSmallest);
  const float halvings = std::floor(clamped * std::numbers::log2e_v<float>);
  const float rest = clamped - (halvings * std::numbers::ln2_v<float>);
  float power = 0.0F;
  for (const float term : kTerms) {
    power = (power * rest) + term;
  }
  // A float's exponent bits start at bit 23, and hold k + 127.
  const auto bits =
      static_cast<std::uint32_t>(static_cast<std::int32_t>(halvings) + 127)
      << 23U;
  return exponent < kSmallest ? 0.0F : power * std::bit_cast<float>(bits);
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
  // whose lobes turn as `parallax` says. `lobes` holds 1 to 32 lobes, and
  // outlives the choice.
  UMBRA_HOST_DEVICE ChosenRegion(
      std::span<const Lobe> lobes,
      const base::math::Pointf<base::math::World>& pivot,
      const base::math::Pointf<base::math::World>& point,
      Parallax parallax) UMBRA_NONBLOCKING : lobes_(lobes) {
    UMBRA_EXPECTS(!lobes.empty(), "a region without lobes is never chosen");
    UMBRA_EXPECTS(lobes.size() <= guiding_internal::kMostLobeSlots,
                  "FieldArrays refuses a region of more than 32 lobes");
    const base::math::Vectorf<base::math::World> to_pivot = pivot - point;
    const bool turns =
        parallax == Parallax::kTurned &&
        base::math::Length(to_pivot) >= guiding_internal::kShortest;
    LobeIndex slot;
    for (const Lobe& lobe : lobes) {
      const base::math::Directionf<base::math::World> mean =
          turns ? Turned(lobe, to_pivot) : lobe.mean;
      Slot(mean_x_, slot) = mean.x();
      Slot(mean_y_, slot) = mean.y();
      Slot(mean_z_, slot) = mean.z();
      Slot(half_kappa_, slot) = 0.5F * lobe.kappa;
      Slot(weighted_peak_, slot) = lobe.weight.Value() * lobe.peak.Value();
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
    float rest = uniform.y();
    const LobeIndex chosen = ChooseLobe(rest);
    const Lobe& lobe = lobes_.subspan(chosen.Position(), 1).front();
    const float cosine = CosineOf(lobe, uniform.x());
    const float sine = std::sqrt(std::fmax(0.0F, 1.0F - (cosine * cosine)));
    const base::quantity::Radians<float> around(
        2.0F * std::numbers::pi_v<float> * rest);
    const base::math::Vectorf<base::math::World> mean(
        Slot(mean_x_, chosen), Slot(mean_y_, chosen), Slot(mean_z_, chosen));
    const base::math::Directionf<base::math::World> direction =
        base::math::AboutAxis(mean,
                              base::math::Vectorf<base::math::World>(
                                  sine * base::math::Cos(around),
                                  sine * base::math::Sin(around), cosine));
    return {.direction = direction, .density = Density(direction)};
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

  // The mean of `lobe` turned toward the point, from which the pivot lies at
  // `to_pivot` (see guiding_field.h). A lobe whose distance is not
  // above 0 and finite keeps its mean, and so does one whose turned mean is
  // too short to have a direction.
  UMBRA_HOST_DEVICE
  [[nodiscard]] static base::math::Directionf<base::math::World> Turned(
      const Lobe& lobe, const base::math::Vectorf<base::math::World>& to_pivot)
      UMBRA_NONBLOCKING {
    if (!(lobe.distance.Value() > 0.0F) ||
        !base::math::IsFinite(lobe.distance.Value())) {
      return lobe.mean;
    }
    const base::math::Normalization<base::math::World, float> turned =
        base::math::Normalized((lobe.distance * lobe.mean) + to_pivot);
    return turned.length > guiding_internal::kShortest ? turned.direction
                                                       : lobe.mean;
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
      const float gap_x = direction.x() - mean_xs.subspan(lane, 1).front();
      const float gap_y = direction.y() - mean_ys.subspan(lane, 1).front();
      const float gap_z = direction.z() - mean_zs.subspan(lane, 1).front();
      const float squared = (gap_x * gap_x) + (gap_y * gap_y) + (gap_z * gap_z);
      into.subspan(lane, 1).front() +=
          peaks.subspan(lane, 1).front() *
          guiding_internal::FastExp(-kappas.subspan(lane, 1).front() * squared);
    }
  }

  // The lobe that `rest` falls in, the weights laid end to end. The last
  // lobe takes what rounding leaves past the others. `rest` becomes its part
  // inside that lobe, stretched back to [0, 1).
  UMBRA_HOST_DEVICE [[nodiscard]] LobeIndex ChooseLobe(float& rest) const
      UMBRA_NONBLOCKING {
    LobeIndex chosen(static_cast<std::uint32_t>(lobes_.size() - 1));
    float before = 0.0F;
    for (LobeIndex place; place < chosen; ++place) {
      const float after =
          before + lobes_.subspan(place.Position(), 1).front().weight.Value();
      if (after > rest) {
        chosen = place;
        break;
      }
      before = after;
    }
    // A uniform may round up to 1, which belongs to no lobe. It then counts
    // as the largest float below 1.
    constexpr float kLargestBelowOne = 0x1.fffffep-1F;
    const float weight =
        lobes_.subspan(chosen.Position(), 1).front().weight.Value();
    rest = weight > 0.0F ? std::fmin(std::fmax((rest - before) / weight, 0.0F),
                                     kLargestBelowOne)
                         : 0.0F;
    return chosen;
  }

  // cos θ of a direction drawn from `lobe` with `uniform`, by inversion (see
  // guiding_field.h). ln(1 + x) is taken by log1p, which keeps its
  // precision for the small x of a wide lobe.
  UMBRA_HOST_DEVICE [[nodiscard]] static float CosineOf(
      const Lobe& lobe, float uniform) UMBRA_NONBLOCKING {
    if (lobe.kappa == 0.0F) {
      return 1.0F - (2.0F * uniform);
    }
    const float cosine =
        1.0F + (std::log1p(-lobe.spread * uniform) / lobe.kappa);
    return std::fmin(std::fmax(cosine, -1.0F), 1.0F);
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
};

}  // namespace umbra::render::backend::guiding

UMBRA_ASSUME_NONNULL_END
