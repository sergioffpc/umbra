// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How finely a subdivision surface is tessellated: until its edges look
// shorter than the dicing rate, in pixels, from the active camera, on the
// instance closest to it over the shutter
// (docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md); and the
// view the subdivided meshes are diced for, from that camera and its images.
//
// Dicing is screen-space adaptive tessellation: a smooth surface is cut
// into triangles small enough that no facet shows in the image, and no
// smaller. A fixed refinement level cannot do both: the level that hides
// the facets of a close surface wastes millions of triangles on a distant
// one. Measuring each edge on screen instead gives every part of the image
// about the same density of triangles. The limit surface and its
// refinement: see src/delegate/subdivision.h.
//
// An edge's length on screen. A pinhole camera of focal length f (meters)
// projects a segment of length ℓ (meters) at distance d (meters) from the
// eye, facing it, onto the film at length f ℓ / d: the segment subtends an
// angle of about ℓ / d radians, small as edges are. A film of width A
// (meters, the aperture) holding R pixels across has R / A pixels per
// meter, so the segment spans
//
//   p = (R f / A) · ℓ / d pixels,
//
// where R f / A is the camera's pixels per radian. umbra takes d as the
// distance from the eye to the nearer of the edge's two ends, no less than
// the near clipping distance, so that an edge that reaches the camera is
// cut finely but finitely. An orthographic camera projects without
// perspective: p = (R / A) · ℓ, R / A its pixels per meter. Pinhole
// projection, the aperture and how it conforms to the image: see
// include/umbra/camera/camera_rays.h and include/umbra/device/image.h.
//
// The estimate ignores foreshortening: an edge seen edge-on projects
// shorter than ℓ / d, but umbra cuts it as if it faced the camera. A
// surface seen at a grazing angle, or in a reflection or refraction that
// magnifies it, is then diced as finely as one that faces the camera, and
// one surface does not change its triangles as its orientation changes.
//
// The edge rate. An edge p pixels long is cut into n = ⌈p / r⌉ segments of
// equal parameter, r the dicing rate in pixels, 1 ≤ n ≤ kMaxEdgeRate. Each
// segment then looks at most about r pixels long.
//
// Where it is measured. A prototype is diced once for all its instances,
// and the camera moves over the shutter. umbra measures from the pair of
// instance transform and camera position, among every motion sample of
// each, that brings the eye closest to the instance's bounds: no instance
// then shows a segment longer than r at any time within the shutter.

#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "host_copy.h"
#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/device/image.h"
#include "umbra/device/render_data.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal::subdivision {

// The most segments an edge is cut into, whatever its length on screen: it
// bounds the triangles of a surface that reaches the camera, to about
// kMaxEdgeRate² per quad face of the cage.
inline constexpr std::uint32_t kMaxEdgeRate = 1024;

// How the active camera's image scales a length: the factor from a length
// in meters, over its distance for a perspective camera, to pixels.
struct ImageScale {
  // Whether the length is divided by its distance from the eye.
  device::Projection projection = device::Projection::kPerspective;
  // The pixels a length spans: per radian of the camera's view for a
  // perspective camera (R f / A above), per meter for an orthographic one
  // (R / A). 0 when there is no camera: every edge is then one segment.
  double pixels_per_unit = 0.0;
  // The distance from the camera below which nothing is seen: its near clipping
  // plane. The least d a perspective length is divided by, so that a point at
  // the eye gives a finite length.
  core::Meters<double> near{0.0};

  friend bool operator==(const ImageScale&, const ImageScale&) = default;
};

// Where a surface is seen from: the transform of its closest instance, and
// the position of the camera then. The subdivision maps its points to world
// space through `object_to_world` and measures edges from `eye`.
struct Viewpoint {
  // In meters: the identity by default.
  math::Transformd<math::Object, math::World> object_to_world;
  // In meters: the origin by default.
  math::Pointd<math::World> eye;
};

// The length in pixels of the segment from `from` to `until`, in meters,
// seen from `eye` through `scale`: p = pixels_per_unit · ℓ / d
// for a perspective camera, ℓ its length and d the distance from the eye to
// its nearer end (no less than the near plane), as if it faced the camera;
// p = pixels_per_unit · ℓ for an orthographic one. Foreshortening is
// ignored, so that a surface seen at a grazing angle, or in a reflection,
// is diced as finely as one that faces the camera.
// NOLINTNEXTLINE(umbra-unit-geometry): in pixels.
[[nodiscard]] double PixelLength(const ImageScale& scale,
                                 const math::Pointd<math::World>& eye,
                                 const math::Pointd<math::World>& from,
                                 const math::Pointd<math::World>& until);

// The segments an edge `pixels` long is cut into so that each is at most
// `dicing_rate` pixels long, ⌈pixels / dicing_rate⌉: at least 1, at most
// kMaxEdgeRate, which a NaN or infinite length also gets. `dicing_rate` is
// positive.
[[nodiscard]] std::uint32_t EdgeRate(double pixels, double dicing_rate);

// The viewpoint of the instance closest to the camera over the shutter: of
// every motion sample of every instance's transform, and every position of
// the camera over the shutter, the pair whose distance from the eye to the
// bounds of `points`, in world space, is the least. `instances` gives the
// motion samples of each instance's transform; `eyes` those of the camera's
// position. With no instance or no eye, the identity and the eye at the
// origin.
[[nodiscard]] Viewpoint ClosestViewpoint(
    std::span<const device::Float3> points,
    std::span<
        const std::span<const math::Transformd<math::Object, math::World>>>
        instances,
    std::span<const math::Pointd<math::World>> eyes);

}  // namespace umbra::delegate::internal::subdivision

namespace umbra::delegate::internal {

// What subdivided meshes are diced for: the image of the active camera, its
// positions over the shutter, in meters, and the dicing rate, in pixels
// (docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md). No
// position when there is no camera: every edge is then one segment. When it
// changes from one frame to the next, every subdivided mesh is refined
// again, so equality is exact.
struct DicingView {
  // How the camera's largest image scales a length.
  subdivision::ImageScale scale;
  // The camera's position, in meters, at each motion sample of its
  // transform; empty when there is no camera.
  std::vector<math::Pointd<math::World>> eyes;
  // The dicing rate r, in pixels: `umbra:dicingRate`, positive.
  double rate = 1.0;

  friend bool operator==(const DicingView&, const DicingView&) = default;
};

// The view of `camera`, sampled over the shutter, whose images are
// `images`, for a dicing rate of `rate` pixels: its positions, one per
// motion sample of its transform, and how its images scale a length. Of
// several images, the one with the most pixels per unit of aperture sets
// the scale, so that none of them shows facets.
[[nodiscard]] DicingView DicingViewOf(const host::Camera& camera,
                                      std::span<const device::Image> images,
                                      double rate);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
