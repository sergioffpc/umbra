// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Points drawn at random on the shape of a light. This file owns how umbra
// draws a point on each shape of
// include/umbra/render/backend/light/light_shapes.h so that every part of the
// surface is equally likely.
//
// Why draw points on a light. A lamp with a size lights a table from every
// point of its surface. The renderer cannot add up all of them, so it picks
// points at random, and averages what they give
// (include/umbra/render/backend/light/light_sampling.h).
//
// Uniform. The points fall evenly: every square centimeter of the surface is as
// likely as any other. On a disk of 2 m², half of the points fall on any 1 m²
// of it. How thickly the points fall is their density
// (include/umbra/render/backend/density/density.h). It is the same everywhere:
//
//   p = 1 / A   per square meter, with A the area of the surface
//
// For the disk of 2 m², that is 0.5 per square meter.
//
// From two numbers to a point. The sampler gives two random numbers, u and v,
// each from 0 to 1. Together they are a point of the unit square, and such
// points fall evenly over the square (include/umbra/base/math/spaces.h). Each
// shape has a map that takes the square onto its surface. The points stay even
// if the map takes equal areas of the square to equal areas of the surface.
//
// The rect. The map stretches the square to W by H, and centers it:
//
//   x = (u − ½) W,   y = (v − ½) H,   A = W H
//
// The disk. v picks the angle around the center, and u the distance r from it.
// The distance r = R u would be wrong. Half of the points would then fall
// within half the radius, on a disk that has only ¼ of the area:
//
//        r = R u: crowded           r = R √u: even
//          ▁▁▁▁▁▁▁                    ▁▁▁▁▁▁▁
//        ╱    ·    ╲                ╱  ·   ·  ╲
//       │   · : ·   │              │ ·   ·   · │
//       │ · ·:●:· · │              │   ·   ·   │
//       │   · : ·   │              │ ·   ·   · │
//        ╲    ·    ╱                ╲  ·   ·  ╱
//          ▔▔▔▔▔▔▔                    ▔▔▔▔▔▔▔
//
// The share u of the points belongs on the share u of the area. The disk of
// radius r has that share when π r² = u π R², which gives r. For u = ½, r is
// 0.71 R:
//
//   r = R √u,   φ = 2π v,   A = π R²
//
// Here φ is the angle, in radians, so 2π is a whole turn.
//
// The sphere. v picks the angle φ around the Z axis, and u the height z, evenly
// from the top to the bottom. That is right because of a fact that Archimedes
// found, the hat-box theorem. Cut a sphere into slices of equal thickness, and
// every slice has the same area of surface:
//
//          ▁▁▁▁▁
//       ╱         ╲      near the top: a short ring, but the surface leans,
//     ╱─────────────╲    so its strip is wide
//    │               │
//    │───────────────│   near the middle: a long ring, but the surface is
//    │               │   upright, so its strip is narrow
//     ╲─────────────╱
//       ╲ ▁▁▁▁▁ ╱
//
// The two effects cancel exactly. A slice of thickness T has the area 2π R T
// wherever it is cut. On a sphere of radius 1 m, every slice of 0.1 m has
// 0.63 m². So
//
//   z = (1 − 2u) R,   φ = 2π v,   A = 4π R²
//
// The cylinder. Cut along its length and unrolled, the tube is a rect, ℓ long
// and 2π R wide. So u picks the place along the axis, and v the angle around
// it:
//
//   x = (u − ½) ℓ,   φ = 2π v,   A = 2π R ℓ
//
// The cost of this choice. From outside a sphere, at least half of its surface
// faces away. Points that fall there give no light. The average is still right,
// but it is noisier than if every point fell on the part that is seen.
//
// Points are in light space, the light's own frame. The code is single-source
// (include/umbra/base/core/single_source.h), and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Sources:
// - Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering:
//   From Theory to Implementation", 4th edition, MIT Press, 2023. Section A.5,
//   the maps of the disk and the sphere, and chapter 6, the shapes' areas.

#pragma once

#include <cmath>
#include <numbers>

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
#include "umbra/render/backend/light/light_shapes.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::light {

// Returns A, the area of the surface of `shape` that emits, in m² of the
// light's own space. A rect and a disk emit from one side. A sphere and a
// cylinder emit from the outside. A is 0 for a shape of no size.
UMBRA_HOST_DEVICE [[nodiscard]] inline float AreaOf(const LightShape& shape)
    UMBRA_NONBLOCKING {
  constexpr float kPi = std::numbers::pi_v<float>;
  // Areas are numbers: no quantity type holds a square meter.
  const float radius = shape.radius.Value();
  switch (shape.kind) {
    case LightShapeKind::kSphere:
      return 4.0F * kPi * radius * radius;
    case LightShapeKind::kRect:
      return shape.width.Value() * shape.height.Value();
    case LightShapeKind::kDisk:
      return kPi * radius * radius;
    case LightShapeKind::kCylinder:
      return 2.0F * kPi * radius * shape.length.Value();
  }
  return 0.0F;
}

// Whether points can be drawn on `shape`. Its area and the density 1/A must
// both be finite and above 0. A light of radius 0 has no surface to draw on.
UMBRA_HOST_DEVICE [[nodiscard]] inline bool HasArea(const LightShape& shape)
    UMBRA_NONBLOCKING {
  const float area = AreaOf(shape);
  return area > 0.0F && base::math::IsFinite(area) &&
         base::math::IsFinite(1.0F / area);
}

// A point drawn on a light's shape.
struct ShapeSample {
  // On the surface, in meters in the light's own space.
  base::math::Pointf<base::math::Light> point;
  // The shape's normal there, on the side it emits from.
  base::math::Normalf<base::math::Light> normal;
  // 1/A, per square meter of the light's own space.
  density::AreaDensity<base::math::Light> density;
};

namespace shape_sampling_internal {

// −Z, the side a rect and a disk emit from.
UMBRA_HOST_DEVICE inline base::math::Normalf<base::math::Light> AgainstZ()
    UMBRA_NONBLOCKING {
  return base::math::Normalf<base::math::Light>::Along({0.0F, 0.0F, -1.0F});
}

// Returns the sample at `radius` from `center` along `outward`. `center` is a
// point inside the shape, and `outward` a vector of length 1.
UMBRA_HOST_DEVICE inline ShapeSample Outward(
    const base::math::Pointf<base::math::Light>& center,
    const base::math::Vectorf<base::math::Light>& outward,
    base::quantity::Meters<float> radius) UMBRA_NONBLOCKING {
  return {
      .point = center + (radius.Value() * outward),
      .normal = base::math::Normalf<base::math::Light>::Along(outward),
      .density = {},
  };
}

// Returns the point and the normal of `shape` at the two numbers of
// `uniform`, the u and v of the file's description: its x is u, `across`, along
// the shape, and its y is v, `around`, around the shape's axis. SampleShape
// fills in the density.
UMBRA_HOST_DEVICE inline ShapeSample Mapped(
    const LightShape& shape,
    const base::math::Point2f<base::math::UnitSquare>& uniform)
    UMBRA_NONBLOCKING {
  const float across = uniform.x();
  const float around = uniform.y();
  const base::quantity::Radians<float> angle(2.0F * std::numbers::pi_v<float> *
                                             around);
  const float cosine = base::math::Cos(angle);
  const float sine = base::math::Sin(angle);
  switch (shape.kind) {
    case LightShapeKind::kSphere: {
      // On a sphere of radius 1, the points at height z = 1 − 2u form a ring of
      // radius √(1 − z²). Written as 2 √(u (1 − u)), it keeps its digits near
      // the top and the bottom, where z² is almost 1.
      const float ring = 2.0F * std::sqrt(across * (1.0F - across));
      return Outward({}, {ring * cosine, ring * sine, 1.0F - (2.0F * across)},
                     shape.radius);
    }
    case LightShapeKind::kRect:
      return {
          .point =
              {
                  (across - 0.5F) * shape.width.Value(),
                  (around - 0.5F) * shape.height.Value(),
                  0.0F,
              },
          .normal = AgainstZ(),
          .density = {},
      };
    case LightShapeKind::kDisk: {
      const float from_center = shape.radius.Value() * std::sqrt(across);
      return {
          .point = {from_center * cosine, from_center * sine, 0.0F},
          .normal = AgainstZ(),
          .density = {},
      };
    }
    case LightShapeKind::kCylinder:
      return Outward({(across - 0.5F) * shape.length.Value(), 0.0F, 0.0F},
                     {0.0F, cosine, sine}, shape.radius);
  }
  return {.point = {}, .normal = AgainstZ(), .density = {}};
}

}  // namespace shape_sampling_internal

// Returns the normal of `shape` at `point`, on the side the shape emits from.
// `point` lies on its surface, in the light's own space. The normal is −Z for a
// rect and a disk. It points away from the center of a sphere, and away from
// the axis of a cylinder.
UMBRA_HOST_DEVICE [[nodiscard]] inline base::math::Normalf<base::math::Light>
NormalAt(const LightShape& shape,
         const base::math::Pointf<base::math::Light>& point) UMBRA_NONBLOCKING {
  const base::math::Vectorf<base::math::Light> from_center =
      point - base::math::Pointf<base::math::Light>();
  switch (shape.kind) {
    case LightShapeKind::kSphere:
      return base::math::Normalf<base::math::Light>::Along(from_center);
    case LightShapeKind::kCylinder:
      return base::math::Normalf<base::math::Light>::Along(
          {0.0F, from_center.y(), from_center.z()});
    case LightShapeKind::kRect:
    case LightShapeKind::kDisk:
      break;
  }
  return shape_sampling_internal::AgainstZ();
}

// Returns a point drawn uniformly over the surface of `shape` by the two
// numbers of `uniform`. The shape has an area (HasArea).
UMBRA_HOST_DEVICE [[nodiscard]] inline ShapeSample SampleShape(
    const LightShape& shape,
    const base::math::Point2f<base::math::UnitSquare>& uniform)
    UMBRA_NONBLOCKING {
  UMBRA_EXPECTS(base::math::IsWithinUnit(uniform),
                "the sampler draws its numbers from the unit square");
  UMBRA_EXPECTS(HasArea(shape),
                "a light whose shape has no area is never chosen");
  ShapeSample sample = shape_sampling_internal::Mapped(shape, uniform);
  sample.density =
      density::AreaDensity<base::math::Light>(1.0F / AreaOf(shape));
  UMBRA_ENSURES(base::math::IsUnitLength(sample.normal),
                "each shape gives its normal a vector of length 1");
  UMBRA_ENSURES(sample.density.Value() > 0.0F,
                "an area that is finite has an inverse above 0");
  return sample;
}

}  // namespace umbra::render::backend::light

UMBRA_ASSUME_NONNULL_END
