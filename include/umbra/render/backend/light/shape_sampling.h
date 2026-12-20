// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Points drawn on the shape of a light, in the light's own space, with the
// density they were drawn with. The code is single-source and on the hot path,
// and never allocates (docs/adr/0003-no-allocations-on-the-hot-path.md). This
// file owns how umbra samples each shape of
// include/umbra/render/backend/light/light_shapes.h.
//
// The points are uniform: every square meter of the surface is as likely as any
// other. The density (include/umbra/render/backend/density/density.h) is then p
// = 1/A per square meter, with A the area of the surface. For example, a disk
// of 2 m² has a density of 0.5 per square meter.
//
// Each shape maps the unit square onto its surface. The map must take equal
// areas of the square to equal areas of the surface. Two uniform numbers u and
// v then become a uniform point:
//
// - A rect, W by H: (u, v) ↦ ((u − ½) W, (v − ½) H). It only scales the square.
//   A = W H.
// - A disk of radius R: the radius r = R √u and the angle φ = 2π v. A thin ring
//   of radius r has the area 2π r dr, so an outer ring must be drawn more often
//   than an inner one. The square root does that. A = π R².
// - A sphere of radius R: the height z = (1 − 2u) R and the angle φ = 2π v
//   around it. Two planes cut a band from a sphere, and the band's area depends
//   only on the distance between the planes. That is Archimedes' hat-box
//   theorem, and it makes a uniform height right. A = 4π R².
// - A cylinder of radius R and length ℓ, without caps: x = (u − ½) ℓ along its
//   axis and the angle φ = 2π v around it. Unrolled, the side is a rect.
//   A = 2π R ℓ.
//
// The cost of this choice. From outside a sphere, at least half of its points
// face away and give no light. The estimate is still right. It is noisier than
// one that draws only the part that a surface sees.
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

// Returns the point and the normal of `shape` at `across` and `around`. They
// are the u and v of the file's description, each within [0, 1]. SampleShape
// fills in the density.
UMBRA_HOST_DEVICE inline ShapeSample Mapped(const LightShape& shape,
                                            float across,
                                            float around) UMBRA_NONBLOCKING {
  const base::quantity::Radians<float> angle(2.0F * std::numbers::pi_v<float> *
                                             around);
  const float cosine = base::math::Cos(angle);
  const float sine = base::math::Sin(angle);
  switch (shape.kind) {
    case LightShapeKind::kSphere: {
      // The radius of the ring at height z, √(1 − z²). It is written as
      // 2 √(u (1 − u)), which stays accurate near the poles.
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
  ShapeSample sample =
      shape_sampling_internal::Mapped(shape, uniform.x(), uniform.y());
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
