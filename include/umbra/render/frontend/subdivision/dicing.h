// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How finely a smooth surface is cut into triangles. This file owns dicing, the
// dicing rate, and the length of an edge on screen. It also builds the dicing
// view: the camera and the images that the meshes are diced for.
//
// The problem. A mesh can stand for a smooth surface, its limit surface
// (include/umbra/render/frontend/subdivision/subdivision.h). The devices render
// only triangles, which are flat. So umbra covers the surface with triangles so
// small that nobody sees they are flat. How small is that? A triangle of 1 cm
// is a speck on a far hill, and a large flat facet on a cup in front of the
// camera. If all triangles were small enough for the cup, the hill would take
// millions of them for nothing.
//
// The solution. What counts is how large a triangle looks in the image. So
// umbra measures the edges of the cage in pixels, and cuts each one into
// segments that look no longer than the dicing rate. The dicing rate is 1 pixel
// unless the render settings say otherwise (`umbra:dicingRate`). The same edge
// gets many segments near the camera, and few far from it:
//
//   near    ├──┼──┼──┼──┼──┼──┼──┼──┤     8 pixels long, 8 segments
//   far     ├──┼──┤                       2 pixels long, 2 segments
//
// Cutting a surface by its size on screen is called dicing
// (docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md).
//
// An edge's length on screen. A perspective camera sees the world from one
// point, the eye. Picture a window at a distance of 1 from the eye. Lines from
// the eye to the two ends of a segment cross the window, and mark there how
// large the segment looks:
//
//                                    ╱┃
//                             ╱       ┃
//                      ╱┃             ┃
//               ╱       ┃ ℓ / d       ┃ ℓ
//        ●──────────────┃─────────────┃
//       eye           window       segment
//        ├───── 1 ──────┤
//        ├───────────── d ────────────┤
//
// The small triangle and the large one have the same shape. The large one is d
// long and ℓ high, so the small one, 1 long, is ℓ / d high. At twice the
// distance, a segment looks half as long. For a short segment, ℓ / d is also
// the angle that it fills at the eye, in radians.
//
// A camera turns that number into pixels by one factor, its pixels per radian.
// The film lies at the focal length f from the eye, so the segment is
// f · ℓ / d long on it. The film is A wide, its aperture, and the image has R
// pixels across it, so one meter of film holds R / A pixels. The length on
// screen, with all lengths in meters, is
//
//   p = (R · f / A) · ℓ / d pixels
//
// For example, R = 1920, f = 0.035 m and A = 0.036 m give about 1867 pixels per
// radian. An edge of 1 cm at 2 m is then about 9.3 pixels long. The camera is
// explained in include/umbra/render/backend/camera/camera_rays.h, and how the
// aperture is fitted to the image in include/umbra/contract/product/image.h.
//
// An orthographic camera shows everything in one size, however far away. There
// the distance plays no part: p = (R / A) · ℓ, and R / A is the pixels per
// meter.
//
// Which distance. The two ends of an edge lie at two distances from the eye.
// umbra takes the nearer one, so that it does not find the edge too short. An
// edge that reaches the eye would have a distance of 0, and an endless length.
// So d is never less than the near clipping distance, closer than which the
// camera sees nothing.
//
// What the measure leaves out. A segment that points toward the eye looks
// shorter than ℓ / d. umbra ignores this foreshortening, and measures each
// segment as if it faced the camera. So a floor seen at a flat angle gets more
// triangles than it needs, and a surface keeps its triangles as it turns. umbra
// does not look at mirrors and lenses in the scene either. A surface that a
// curved mirror enlarges is cut for its plain distance.
//
// The edge rate. An edge of p pixels is cut into n = p / r segments, rounded
// up, with r the dicing rate. For 9.3 pixels and a rate of 1, that is 10. n is
// at least 1 and at most kMaxEdgeRate. The segments are equal steps of the
// edge's parameter, and so only about equal in length. Refine asks for shorter
// segments on a quad, so that the diagonals of its triangles stay within r too
// (src/render/frontend/subdivision/subdivision.cc).
//
// Which instance, and when. A mesh may stand in the scene many times, as
// instances (include/umbra/render/frontend/delegate/instancer.h). It is cut
// once, and all instances share the triangles. The instances and the camera may
// also move while the shutter is open. umbra pairs every position of the camera
// with every place of every instance over the shutter. It measures from the
// pair that shows the instance largest. The other instances look smaller, so
// they get finer triangles than they need.
//
// Two things make an instance look large: it is close, or its transform makes
// it large. The scale s of a transform is the most that it stretches a length.
// It may stretch each direction by a different factor, and then the largest
// counts. Let d be the distance from the eye to the box around the instance.
// The instance with the largest s / d is the one that looks largest. For
// example, take one instance at 2 m with a scale of 1, and one at 4 m with a
// scale of 10:
//
//   instance    s     d      s / d
//   near        1     2 m    0.5
//   large      10     4 m    2.5       looks 5 times as large
//
// As for an edge, d is never less than the near clipping distance. For an
// orthographic camera the distance plays no part, and the largest s alone
// decides.
//
// This picks one instance for the whole mesh, and each edge is then measured
// there. A single edge may still look longer than r on another instance. That
// can happen where a transform stretches one direction more than another, and
// where another instance brings a different part of the mesh close to the eye.
// Where the points of the mesh itself move, the edges are measured at the frame
// alone.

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

// A pixel, as the unit of a length on screen. An edge's length in the image
// and the dicing rate are both in pixels. Such a length has no direction, so
// it is no vector of raster space (include/umbra/base/math/spaces.h).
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
// bounds the triangles of a surface that reaches the camera. A quad face of
// the cage becomes at most about 1024 × 1024 cells of two triangles each, some
// two million.
inline constexpr SegmentCount kMaxEdgeRate(1024);

// The factor that turns a length in meters into pixels, for the active
// camera's image. A perspective camera first divides the length by its
// distance.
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

// Where a surface is seen from: the transform of the instance that looks
// largest, and the camera's position that is closest to it. The two may come
// from two times within the shutter. The subdivision carries the surface's
// points to world space by `object_to_world`, and measures edges from `eye`.
struct Viewpoint {
  // In meters. The identity by default.
  base::math::Transformd<base::math::Object, base::math::World> object_to_world;
  // In meters. The origin by default.
  base::math::Pointd<base::math::World> eye;
};

// The length in pixels of the segment from `from` to `until`, seen from
// `eye` through `scale`. The points are in meters. With ℓ the segment's
// length, and d the distance from the eye to its nearer end, no less than the
// near clipping distance:
// - a perspective camera gives pixels_per_unit · ℓ / d;
// - an orthographic camera gives pixels_per_unit · ℓ.
//
// Both measure the segment as if it faced the camera.
[[nodiscard]] Pixels<double> PixelLength(
    const ImageScale& scale, const base::math::Pointd<base::math::World>& eye,
    const base::math::Pointd<base::math::World>& from,
    const base::math::Pointd<base::math::World>& until);

// The number of segments that an edge `length` long on screen is cut into,
// so that each is at most `dicing_rate` long. The count is
// `length` / `dicing_rate`, rounded up, at least 1 and at most kMaxEdgeRate. A
// NaN or infinite length gets kMaxEdgeRate. `dicing_rate` is positive.
[[nodiscard]] SegmentCount EdgeRate(Pixels<double> length,
                                    Pixels<double> dicing_rate);

// The viewpoint of the instance that looks largest through `scale` over the
// shutter. `instances` gives the motion samples of each instance's transform.
// `eyes` gives the camera's positions over the shutter. Of every transform and
// every eye, the function picks the pair with the largest s / d. s is the
// largest scale of the transform. d is the distance from the eye to the box
// around `points`, in world space, no less than the near clipping distance. An
// orthographic camera compares s alone. Of pairs that are equal, the function
// picks the one with the least distance. With no eye, the result is the
// identity and the eye at the origin. With no instance, it is the identity and
// the first eye.
[[nodiscard]] Viewpoint LargestViewpoint(
    const ImageScale& scale, std::span<const contract::prim::Float3> points,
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
// dicing rate `rate`. It holds one camera position per motion sample of the
// camera's transform, and how the images scale a length. Of several images,
// the one with the most pixels per meter of aperture sets the scale, so that
// none of them shows facets.
[[nodiscard]] DicingView DicingViewOf(
    const scene::Camera& camera,
    std::span<const contract::product::Image> images, Pixels<double> rate);

}  // namespace umbra::render::frontend::subdivision

UMBRA_ASSUME_NONNULL_END
