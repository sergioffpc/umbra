// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Dicing decides how finely a subdivision surface is cut into triangles.
// umbra cuts each edge until it looks shorter than the dicing rate, in
// pixels, from the active camera. It measures from the instance closest to
// the camera over the shutter
// (docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md). This file
// also builds the dicing view: the camera and images the meshes are diced
// for.
//
// Dicing is screen-space adaptive tessellation. It cuts a smooth surface
// into triangles just small enough that no facet shows in the image. A
// fixed refinement level cannot do that everywhere. The level that hides the
// facets of a close surface wastes millions of triangles on a distant one.
// Measuring each edge on screen gives every part of the image about the same
// density of triangles. The limit surface and its refinement are explained
// in include/umbra/render/frontend/subdivision/subdivision.h.
//
// An edge's length on screen. A pinhole camera makes a far edge look
// shorter, in proportion to its distance. Take a camera of focal length f,
// and a segment of length ℓ at distance d from the eye, facing it, all in
// meters. The segment subtends an angle of about ℓ / d radians, since edges
// are small. It projects onto the film at length f · ℓ / d. A film of width
// A (the aperture, in meters) with R pixels across has R / A pixels per
// meter. So the segment spans
//
//   p = (R · f / A) · ℓ / d pixels,
//
// where R · f / A is the camera's pixels per radian. For example, R = 1920,
// f = 0.035 m and A = 0.036 m give about 1867 pixels per radian. An edge of
// 1 cm at 2 m then spans about 9.3 pixels.
//
// umbra takes d as the distance from the eye to the nearer of the edge's two
// ends. d is never less than the near clipping distance. So an edge that
// reaches the camera is cut finely, but into a finite number of segments. An
// orthographic camera projects without perspective: p = (R / A) · ℓ, with
// R / A its pixels per meter. Pinhole projection and the aperture are
// explained in include/umbra/render/backend/camera/camera_rays.h. How the
// aperture conforms to the image is in include/umbra/contract/product/image.h.
//
// The estimate ignores foreshortening. An edge seen edge-on projects shorter
// than ℓ / d, but umbra cuts it as if it faced the camera. So a surface seen
// at a grazing angle is diced as finely as one that faces the camera. So is
// a surface that a reflection or a refraction magnifies. And a surface keeps
// its triangles when its orientation changes.
//
// The edge rate. An edge p pixels long is cut into n = ⌈p / r⌉ segments of
// equal parameter, with r the dicing rate in pixels. n stays within
// 1 ≤ n ≤ kMaxEdgeRate. Each segment then looks at most about r pixels long.
//
// Where it is measured. A prototype is diced once for all its instances, and
// the camera moves over the shutter. umbra looks at every motion sample of
// each instance's transform and of the camera's position. It measures from
// the pair that brings the eye closest to the instance's bounds. Then no
// instance shows a segment longer than r at any time in the shutter.

#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/image.h"
#include "umbra/render/frontend/scene/host_copy.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::subdivision {

// A pixel, as the unit of a length on screen. Dicing measures an edge's
// length in the image by it, and the dicing rate is one too. A length on
// screen has no direction, so it is no vector of the Raster plane.
struct Pixel {
  static constexpr base::quantity::UnitScaling kScaling =
      base::quantity::UnitScaling::kFixed;
  static constexpr std::string_view kSymbol = "px";
};

// A length on screen, in pixels.
template <typename Rep>
using Pixels = base::quantity::Quantity<Pixel, Rep>;

// Is the tag of the segments an edge of the cage is cut into.
struct EdgeSegment {
  using Rep = std::uint32_t;
};

// How many segments an edge is cut into: its edge rate.
using SegmentCount = base::quantity::Count<EdgeSegment>;

// The most segments an edge is cut into, whatever its length on screen. It
// bounds the triangles of a surface that reaches the camera to about
// kMaxEdgeRate² per quad face of the cage.
inline constexpr SegmentCount kMaxEdgeRate(1024);

// How the active camera's image scales a length to pixels. The length is in
// meters. A perspective camera divides it by its distance first.
struct ImageScale {
  // Whether the length is divided by its distance from the eye.
  contract::prim::Projection projection =
      contract::prim::Projection::kPerspective;
  // The pixels that one unit of the measure spans. A perspective camera
  // measures ℓ / d, a number, and gives the pixels per radian of its view
  // (R · f / A above). An orthographic camera measures ℓ in meters, and
  // gives the pixels per meter (R / A). It is 0 when there is no camera,
  // and every edge is then one segment.
  Pixels<double> pixels_per_unit{0.0};
  // The distance of the camera's near clipping plane. Nothing nearer is
  // seen. A perspective length is divided by no d less than this, so a
  // point at the eye gives a finite length.
  base::quantity::Meters<double> near{0.0};

  friend bool operator==(const ImageScale&, const ImageScale&) = default;
};

// Where a surface is seen from: the transform of its closest instance, and
// the camera's position at that time. The subdivision maps the surface's
// points to world space through `object_to_world`. It measures edges from
// `eye`.
struct Viewpoint {
  // In meters. The identity by default.
  base::math::Transformd<base::math::Object, base::math::World> object_to_world;
  // In meters. The origin by default.
  base::math::Pointd<base::math::World> eye;
};

// The length in pixels of the segment from `from` to `until`, seen from
// `eye` through `scale`. The points are in meters. A perspective camera
// gives p = pixels_per_unit · ℓ / d, as if the segment faced the camera.
// Here ℓ is the segment's length, and d the distance from the eye to its
// nearer end, no less than the near plane. An orthographic camera gives
// p = pixels_per_unit · ℓ. The length ignores foreshortening, as the file
// description explains.
[[nodiscard]] Pixels<double> PixelLength(
    const ImageScale& scale, const base::math::Pointd<base::math::World>& eye,
    const base::math::Pointd<base::math::World>& from,
    const base::math::Pointd<base::math::World>& until);

// The number of segments that an edge `length` long on screen is cut into,
// so that each is at most `dicing_rate` long. The count is
// ⌈length / dicing_rate⌉, at least 1 and at most kMaxEdgeRate. A NaN or
// infinite length gets kMaxEdgeRate. `dicing_rate` is positive.
[[nodiscard]] SegmentCount EdgeRate(Pixels<double> length,
                                    Pixels<double> dicing_rate);

// The viewpoint of the instance closest to the camera over the shutter.
// `instances` gives the motion samples of each instance's transform. `eyes`
// gives the camera's positions over the shutter. Of every transform and
// every eye, the function picks the pair with the least distance from the
// eye to the bounds of `points`, in world space. With no eye, the result is
// the identity and the eye at the origin. With no instance, it is the
// identity and the first eye.
[[nodiscard]] Viewpoint ClosestViewpoint(
    std::span<const contract::prim::Float3> points,
    std::span<const std::span<
        const base::math::Transformd<base::math::Object, base::math::World>>>
        instances,
    std::span<const base::math::Pointd<base::math::World>> eyes);

}  // namespace umbra::render::frontend::subdivision

namespace umbra::render::frontend::subdivision {

// What subdivided meshes are diced for: the image of the active camera, the
// camera's positions over the shutter in meters, and the dicing rate in
// pixels (docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md).
// With no camera there is no position, and every edge is one segment. When
// the dicing view changes from one frame to the next, every subdivided mesh
// is refined again. So equality is exact.
struct DicingView {
  // How the camera's largest image scales a length.
  ImageScale scale;
  // The camera's position, in meters, at each motion sample of its
  // transform. Empty when there is no camera.
  std::vector<base::math::Pointd<base::math::World>> eyes;
  // The dicing rate r, from `umbra:dicingRate`. Positive.
  Pixels<double> rate{1.0};

  friend bool operator==(const DicingView&, const DicingView&) = default;
};

// The dicing view of `camera` over the shutter, for its `images` and the
// dicing rate `rate`. It holds one camera position per motion
// sample of the camera's transform, and how the images scale a length. Of
// several images, the one with the most pixels per unit of aperture sets
// the scale. Then none of the images shows facets.
[[nodiscard]] DicingView DicingViewOf(
    const scene::Camera& camera,
    std::span<const contract::product::Image> images, Pixels<double> rate);

}  // namespace umbra::render::frontend::subdivision

UMBRA_ASSUME_NONNULL_END
