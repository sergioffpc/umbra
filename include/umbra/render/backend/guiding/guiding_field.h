// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A guiding field, as the devices read it: which directions a bounce should
// take from a point of the scene, and how likely each direction is. This file
// owns what a guiding field, a region and a lobe are, and how a bounce reads
// them.
//
// The problem. A path tracer follows a path of light backward, from the camera
// into the scene. At each bounce it picks the next direction from the material
// alone. In a room lit through a small window, few of those directions find the
// window, and the image is grainy.
//
// The solution. Path guiding learns, before a frame renders, from which
// directions light reaches each part of the scene
// (include/umbra/base/bridge/openpgl/field.h trains it). What it learns is a
// guiding field. A bounce asks the field for a direction, and so goes the ways
// that light comes from more often. It also asks the field how likely a
// direction is: its density per steradian
// (include/umbra/render/backend/density/density.h says what a density and a
// steradian are). The image converges to the same result, with less noise.
//
// Regions. Light comes from other directions at other places, so the field
// splits the box of the scene into regions. A tree finds the region of a point.
// Each node of the tree cuts a box in two on one axis, at a position. A point
// at or above the position goes to the second part, and a point below it to the
// first. A node that cuts nothing is a leaf, and names a region. Seen from
// above, a box cut three times holds four regions:
//
//   ┌───────────┬───────────┐
//   │           │     B     │
//   │     A     ├─────┬─────┤
//   │           │  C  │  D  │
//   └───────────┴─────┴─────┘
//            x = 5
//
// Lobes. A region holds up to 32 lobes. A lobe is a bump of directions around
// one direction, its mean. Its density is highest toward the mean, and falls
// the farther a direction turns away from it. A number κ (kappa), at least 0,
// sets its width. κ = 0 spreads the lobe evenly over every direction. A larger
// κ makes it narrower: most of its directions lie within about 1/√κ radians of
// the mean, so κ = 100 keeps them within about 6 degrees. A floor lit through a
// window, seen from the side:
//
//            window
//            ▒▒▒▒
//              ╲      ╱ ╲  a narrow lobe toward the window,
//               ╲    ╱   ╲ and a wide one toward the bright wall
//                ╲  ╱     ╲
//   ───────────── ● ────────── floor
//
// The density of one lobe, toward a direction at the angle θ from its mean, is
//
//   p = c · e^(κ (cos θ − 1))
//
// cos θ is 1 toward the mean, where p is c, the lobe's peak, and −1 away from
// it (include/umbra/base/math/direction.h explains the cosine). The peak makes
// the lobe's densities add up to 1 over the sphere: c = κ / (2π (1 − e^(−2κ))),
// and 1/(4π) when κ is 0. This bump is the von Mises-Fisher distribution.
//
// Each lobe also has a weight, its share of the region's bounces. The weights
// of a region add up to 1. The region's density is the sum of its lobes'
// densities, each times its weight: a mixture, as density.h explains.
//
// For a narrow lobe, cos θ − 1 is tiny near the mean, and the rounding of cos θ
// is large beside it: κ multiplies that rounding. So Density takes cos θ − 1 as
// −d²/2, where d is the distance between the tips of the two directions, drawn
// from one point. For two directions of length 1, the two are equal, and d
// rounds far less.
//
// Turning toward the point. A lobe's mean points from one point of its region,
// the pivot, toward where the light comes from, a known distance away. From
// another point of the region, that light lies a little elsewhere. So the
// reader turns the mean toward the light, as seen from the point:
//
//           light
//             ●
//            ╱ ╲
//      mean ╱   ╲ the turned mean
//          ╱     ╲
//         ●───────●
//       pivot   point
//
//   turned mean = the direction of mean · distance + (pivot − point)
//
// A light at an infinite distance, such as the sky, turns nothing.
//
// Neighbours. If each point read the region that holds it, the field would
// change all at once at the border of two regions, and the border could show
// in the image. So a field may read one of the 4 regions nearest to the point
// instead, each with the same probability, chosen by a random number. Each
// region lists up to 8 regions near it, itself among them, each with a
// position to measure the distance to. Over many bounces, a point reads its 4
// nearest regions alike, and the borders blur. The field says which of the two
// ways it is read.
//
// One choice per bounce. A bounce chooses one region with Choose, and keeps
// it. It draws its direction from that region, and asks that region for every
// density it needs. Multiple importance sampling compares the field's density
// of a direction with the material's
// (include/umbra/render/backend/density/mis_weight.h). The density of a drawn
// direction is then that of the region that drew it.
//
// Drawing a direction. Sample takes two random numbers u and v, in [0, 1). v
// first chooses a lobe, a heavier one more often: the lobes' weights lie end to
// end along [0, 1), and v falls in one of them. The part of v inside that
// lobe's weight, stretched back to [0, 1), is v'. Then u gives the angle θ from
// the lobe's mean, and v' the angle φ around the mean:
//
//   cos θ = 1 + ln(1 − (1 − e^(−2κ)) u) / κ          φ = 2π v'
//
// Those angles turn the numbers spread evenly from 0 to 1 into directions with
// the lobe's density. This is inversion, which
// include/umbra/render/backend/density/discrete_choice.h explains. The
// stretch of v loses a few of its digits, which matter less to φ than to θ,
// whose lobe may be narrow. Open PGL shares the numbers out the same way.
//
// No answer. Outside the field's box, the field knows nothing. A region may
// have no lobes, where the training saw no light. In both cases Choose returns
// no region, and the bounce draws from its material alone.
//
// The arrays. A field is plain arrays: the tree's nodes, the regions, their
// neighbours and the lobes, in the layout of Open PGL's
// openpgl/surfacefieldexport.h. FieldArrays checks them once, before any
// device reads them (include/umbra/render/backend/guiding/field_arrays.h). A
// GuidingField views the checked arrays. Its code is single-source
// (include/umbra/base/core/single_source.h), and neither allocates nor waits
// (docs/adr/0003-no-allocations-on-the-hot-path.md,
// docs/adr/0086-nothing-on-the-hot-path-waits.md).
//
// Sources:
// - Jiří Vorba, Ondřej Karlík, Martin Šik, Tobias Ritschel and Jaroslav
//   Křivánek, "On-line Learning of Parametric Mixture Models for Light
//   Transport Simulation", ACM Transactions on Graphics 33(4), 2014: guiding
//   by mixtures of lobes, learned from the paths.
// - Lukas Ruppert, Sebastian Herholz and Hendrik P. A. Lensch, "Robust Fitting
//   of Parallax-Aware Mixtures for Path Guiding", ACM Transactions on Graphics
//   39(4), 2020: the turn of the lobes toward the point, and the choice among
//   the nearest regions.
// - Wenzel Jakob, "Numerically stable sampling of the von Mises-Fisher
//   distribution on S² (and other tricks)", 2012: the drawing of θ.

#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>
#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/trigonometry.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/guiding/field_layout.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::guiding {

// A lobe of a region: a bump of directions around its mean (see the file's
// description).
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

// The low bits of a neighbour's key, which hold its position in the list: up
// to kMostNeighbours, 8, in 3 bits.
inline constexpr std::uint32_t kPositionMask = 7;

// Whether a region's lobes turn toward the point it is read at.
enum class Turn : std::uint8_t {
  // They stay: the field does not turn, or the point is the pivot.
  kNone,
  // They turn, by their distances.
  kByDistance,
};

}  // namespace guiding_internal

// The region a bounce chose, read at its point. A bounce keeps it for its
// direction and for every density it needs (see the file's description).
class ChosenRegion {
 public:
  // The region of `lobes`, of pivot `pivot`, read at `point`, in a field
  // whose lobes turn as `parallax` says. `lobes` is not empty, and outlives
  // the choice.
  UMBRA_HOST_DEVICE ChosenRegion(
      std::span<const Lobe> lobes,
      const base::math::Pointf<base::math::World>& pivot,
      const base::math::Pointf<base::math::World>& point,
      Parallax parallax) UMBRA_NONBLOCKING
      : lobes_(lobes),
        to_pivot_(pivot - point),
        turn_(parallax == Parallax::kTurned && base::math::Length(to_pivot_) >=
                                                   guiding_internal::kShortest
                  ? guiding_internal::Turn::kByDistance
                  : guiding_internal::Turn::kNone) {
    UMBRA_EXPECTS(!lobes.empty(), "a region without lobes is never chosen");
  }

  // The density per steradian with which Sample draws `direction`: the sum
  // over the lobes of weight × c × e^(κ (cos θ − 1)).
  UMBRA_HOST_DEVICE [[nodiscard]] density::SolidAngleDensity<base::math::World>
  Density(const base::math::Directionf<base::math::World>& direction) const
      UMBRA_NONBLOCKING {
    density::SolidAngleDensity<base::math::World> sum;
    for (const Lobe& lobe : lobes_) {
      const base::math::Vectorf<base::math::World> gap =
          direction.AsVector() - MeanOf(lobe).AsVector();
      // cos θ − 1 = −d²/2, as the file's description says.
      const float exponent = -0.5F * lobe.kappa * base::math::Dot(gap, gap);
      sum = sum + (lobe.weight * density::SolidAngleDensity<base::math::World>(
                                     lobe.peak.Value() * std::exp(exponent)));
    }
    return sum;
  }

  // Draws a direction with `uniform`, as the file's description says, and
  // gives its density.
  UMBRA_HOST_DEVICE [[nodiscard]] FieldSample Sample(
      const base::math::Point2f<base::math::UnitSquare>& uniform) const
      UMBRA_NONBLOCKING {
    UMBRA_EXPECTS(base::math::IsWithinUnit(uniform),
                  "the sampler draws its numbers from the unit square");
    float rest = uniform.y();
    const Lobe& lobe = ChooseLobe(rest);
    const float cosine = CosineOf(lobe, uniform.x());
    const float sine = std::sqrt(std::fmax(0.0F, 1.0F - (cosine * cosine)));
    const base::quantity::Radians<float> around(
        2.0F * std::numbers::pi_v<float> * rest);
    const base::math::Directionf<base::math::World> direction =
        base::math::AboutAxis(MeanOf(lobe).AsVector(),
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
  // The mean of `lobe`, seen from the point (see the file's description).
  UMBRA_HOST_DEVICE [[nodiscard]] base::math::Directionf<base::math::World>
  MeanOf(const Lobe& lobe) const UMBRA_NONBLOCKING {
    if (turn_ == guiding_internal::Turn::kNone ||
        !(lobe.distance.Value() > 0.0F) ||
        !base::math::IsFinite(lobe.distance.Value())) {
      return lobe.mean;
    }
    const base::math::Normalization<base::math::World, float> turned =
        base::math::Normalized((lobe.distance * lobe.mean) + to_pivot_);
    return turned.length > guiding_internal::kShortest ? turned.direction
                                                       : lobe.mean;
  }

  // The lobe that `rest` falls in, the weights laid end to end. The last lobe
  // takes what rounding leaves past the others. `rest` becomes its part inside
  // that lobe, stretched back to [0, 1).
  UMBRA_HOST_DEVICE [[nodiscard]] const Lobe& ChooseLobe(float& rest) const
      UMBRA_NONBLOCKING {
    const Lobe* chosen = &lobes_.back();
    float before = 0.0F;
    for (const Lobe& lobe : lobes_.first(lobes_.size() - 1)) {
      const float after = before + lobe.weight.Value();
      if (after > rest) {
        chosen = &lobe;
        break;
      }
      before = after;
    }
    // A uniform may round up to 1, which belongs to no lobe. It then counts
    // as the largest float below 1.
    constexpr float kLargestBelowOne = 0x1.fffffep-1F;
    const float weight = chosen->weight.Value();
    rest = weight > 0.0F ? std::fmin(std::fmax((rest - before) / weight, 0.0F),
                                     kLargestBelowOne)
                         : 0.0F;
    return *chosen;
  }

  // cos θ of a direction drawn from `lobe` with `uniform`, by inversion (see
  // the file's description). ln(1 + x) is taken by log1p, which keeps its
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
  // From the point to the region's pivot.
  base::math::Vectorf<base::math::World> to_pivot_;
  // Whether the means turn toward the point.
  guiding_internal::Turn turn_;
};

// A guiding field, as a device reads it: a view of the checked arrays that
// FieldArrays holds, or of copies of them in a device's memory.
struct GuidingField {
  // The box of the tree, faces included. The field has no answer outside it.
  base::math::Boxf<base::math::World> bounds;
  // The tree's nodes. Node 0 is the root.
  std::span<const Node> nodes;
  // The regions.
  std::span<const Region> regions;
  // The neighbours of every region, one region's after another's.
  std::span<const Neighbour> neighbours;
  // The lobes of every region, one region's after another's.
  std::span<const Lobe> lobes;
  // How the region that answers is chosen.
  Lookup lookup = Lookup::kRegion;
  // Whether the lobes turn toward the point.
  Parallax parallax = Parallax::kFixed;

  // The region that answers at `point`, chosen with `uniform` in [0, 1) when
  // the field reads one of the nearest. None outside the box, and where the
  // region chosen has no lobes.
  UMBRA_HOST_DEVICE [[nodiscard]] std::optional<ChosenRegion> Choose(
      const base::math::Pointf<base::math::World>& point,
      float uniform) const UMBRA_NONBLOCKING {
    UMBRA_EXPECTS(base::math::IsWithinUnit(uniform),
                  "the sampler draws its numbers from [0, 1]");
    if (!IsInside(point)) {
      return std::nullopt;
    }
    const RegionIndex leaf = LeafOf(point);
    const RegionIndex index =
        lookup == Lookup::kNearest ? NearestOf(leaf, point, uniform) : leaf;
    const Region& region = regions.subspan(index.Position(), 1).front();
    if (region.lobe_count == LobeCount()) {
      return std::nullopt;
    }
    return ChosenRegion(
        lobes.subspan(region.first_lobe.Position(), region.lobe_count.Value()),
        region.pivot, point, parallax);
  }

 private:
  // Whether `point` lies in the box, faces included. A NaN does not.
  UMBRA_HOST_DEVICE [[nodiscard]] bool IsInside(
      const base::math::Pointf<base::math::World>& point) const
      UMBRA_NONBLOCKING {
    const base::math::Pointf<base::math::World>& low = bounds.Min();
    const base::math::Pointf<base::math::World>& high = bounds.Max();
    return point.x() >= low.x() && point.x() <= high.x() &&
           point.y() >= low.y() && point.y() <= high.y() &&
           point.z() >= low.z() && point.z() <= high.z();
  }

  // The region of the leaf that holds `point`, down the tree from its root.
  UMBRA_HOST_DEVICE [[nodiscard]] RegionIndex LeafOf(
      const base::math::Pointf<base::math::World>& point) const
      UMBRA_NONBLOCKING {
    Node node = nodes.front();
    while (node.cut() != Cut::kLeaf) {
      const std::size_t next =
          node.first_child().Position() +
          (CoordinateOf(point, node.cut()) >= node.split() ? 1U : 0U);
      node = nodes.subspan(next, 1).front();
    }
    return node.region();
  }

  // The coordinate of `point` on the axis that `cut` cuts.
  UMBRA_HOST_DEVICE [[nodiscard]] static float CoordinateOf(
      const base::math::Pointf<base::math::World>& point,
      Cut cut) UMBRA_NONBLOCKING {
    if (cut == Cut::kX) {
      return point.x();
    }
    return cut == Cut::kY ? point.y() : point.z();
  }

  // The region chosen with `uniform` among the kNearestChoices neighbours of
  // `leaf` nearest to `point`. Two at the same distance are ordered as Open
  // PGL orders them: the low 3 bits of the squared distance, as an integer,
  // give way to the neighbour's position in the list.
  UMBRA_HOST_DEVICE [[nodiscard]] RegionIndex NearestOf(
      RegionIndex leaf, const base::math::Pointf<base::math::World>& point,
      float uniform) const UMBRA_NONBLOCKING {
    const Region& region = regions.subspan(leaf.Position(), 1).front();
    const std::span<const Neighbour> near = neighbours.subspan(
        region.first_neighbour.Position(), region.neighbour_count.Value());
    std::array<std::uint32_t, kMostNeighbours.Value()> storage{};
    const std::span<std::uint32_t> keys = std::span(storage).first(near.size());
    std::uint32_t position = 0;
    for (const Neighbour& neighbour : near) {
      const base::math::Vectorf<base::math::World> gap =
          neighbour.position - point;
      keys.subspan(position, 1).front() =
          (std::bit_cast<std::uint32_t>(base::math::Dot(gap, gap)) &
           ~guiding_internal::kPositionMask) |
          position;
      ++position;
    }
    const auto choices = static_cast<std::uint32_t>(
        near.size() < kNearestChoices.Value() ? near.size()
                                              : kNearestChoices.Value());
    const NeighbourIndex rank(static_cast<std::uint32_t>(
        std::fmin(uniform * static_cast<float>(choices),
                  static_cast<float>(choices - 1))));
    return near
        .subspan(KeyOfRank(keys, rank) & guiding_internal::kPositionMask, 1)
        .front()
        .region;
  }

  // The key of rank `rank`, from 0 for the smallest, among `keys`, which
  // differ from each other. It spends `keys`.
  UMBRA_HOST_DEVICE [[nodiscard]] static std::uint32_t KeyOfRank(
      std::span<std::uint32_t> keys, NeighbourIndex rank) UMBRA_NONBLOCKING {
    std::uint32_t smallest = 0;
    for (std::uint32_t found = 0; found <= rank.Value(); ++found) {
      std::uint32_t* least = &keys.front();
      for (std::uint32_t& key : keys) {
        least = key < *least ? &key : least;
      }
      smallest = *least;
      *least = ~std::uint32_t{0};
    }
    return smallest;
  }
};
}  // namespace umbra::render::backend::guiding

UMBRA_ASSUME_NONNULL_END
