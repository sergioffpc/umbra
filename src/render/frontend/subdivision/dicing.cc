// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file measures an edge's length on screen, and finds the viewpoint
// that shows a surface largest. Dicing is explained in
// include/umbra/render/frontend/subdivision/dicing.h.
//
// 1. DicingViewOf finds how the images scale a length:
//    a. It fits the camera's aperture to each image, and divides the image's
//       pixels by the aperture. That gives pixels per meter of film.
//    b. It keeps the largest value over both axes and all images. The finest
//       image then shows no facets, and neither do the others.
//    c. For a perspective camera, it multiplies by the focal length, which
//       gives pixels per radian.
//    d. It takes the camera's position at each motion sample.
// 2. LargestViewpoint finds where a surface is seen from:
//    a. It puts a box around the cage's points, in object space.
//    b. It carries the box to world space by every motion sample of every
//       instance's transform.
//    c. For each transform, it takes the eye closest to the box, and the
//       transform's largest scale.
//    d. It divides the distance by the scale. That is how far away an instance
//       of scale 1 looks as large. An instance at 4 m with a scale of 10 looks
//       as large as one at 0.4 m with a scale of 1. For an orthographic camera,
//       1 m stands for every distance.
//    e. It keeps the transform and the eye where this is least.
// 3. PixelLength divides an edge's length in world space by the distance from
//    the eye to its nearer end, and scales the result to pixels.
// 4. EdgeRate turns pixels into a count of segments.

#include "umbra/render/frontend/subdivision/dicing.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <ranges>
#include <span>
#include <tuple>
#include <vector>

#include "umbra/base/math/box.h"
#include "umbra/base/math/decomposition.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/image.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::subdivision {
namespace {

// The box around `points`, with its sides along the axes of object space, in
// meters. Empty for no points.
base::math::Boxd<base::math::Object> BoundsOf(
    std::span<const contract::prim::Float3> points) {
  base::math::Boxd<base::math::Object> box;
  for (const contract::prim::Float3& point : points) {
    box.ExtendBy(base::math::Pointd<base::math::Object>(point.value));
  }
  return box;
}

// The distance from `point` to `box`, in world space. It is 0 inside the box.
base::quantity::Meters<double> DistanceToBox(
    const base::math::Pointd<base::math::World>& point,
    const base::math::Boxd<base::math::World>& box) {
  return base::quantity::Meters<double>(
      Length(point - base::math::ClosestPoint(box, point)));
}

// The distance that the measure of `scale` divides a length by, at `distance`
// from the eye. A perspective camera divides by the distance itself. The near
// plane, or else the least positive double, keeps it above 0. An orthographic
// camera shows a length in one size at every distance, so 1 m stands for them
// all.
base::quantity::Meters<double> MeasuredDistance(
    const ImageScale& scale, base::quantity::Meters<double> distance) {
  using base::quantity::Meters;
  if (scale.projection == contract::prim::Projection::kOrthographic) {
    return Meters<double>(1.0);
  }
  return std::max({
      distance,
      scale.near,
      Meters<double>(std::numeric_limits<double>::min()),
  });
}

// A viewpoint, and what tells how large it shows the surface.
struct Candidate {
  Viewpoint viewpoint;
  // How far away the surface looks as large with a scale of 1: the measured
  // distance over the transform's largest scale. The less it is, the larger the
  // surface looks. A scale of 0 gives infinity.
  base::quantity::Meters<double> apparent_distance{
      std::numeric_limits<double>::infinity()};
  // The distance from the eye to the box around the instance.
  base::quantity::Meters<double> distance{
      std::numeric_limits<double>::infinity()};
};

// Whether `candidate` shows the surface larger than `largest` does. Of two that
// show it equally large, such as two within the near plane, the closer one
// counts as the larger.
bool IsLarger(const Candidate& candidate, const Candidate& largest) {
  return std::tie(candidate.apparent_distance, candidate.distance) <
         std::tie(largest.apparent_distance, largest.distance);
}

// The candidate of the camera position in `eyes` closest to `bounds` carried by
// `object_to_world`. `eyes` is not empty. The scale is the same for every eye,
// so the closest one sees the instance largest. The box in world space goes
// around the corners of the transformed box, not around the transformed points.
// So it may be larger than it has to be, and the distance shorter than the real
// one.
Candidate ClosestEye(
    const ImageScale& scale, const base::math::Boxd<base::math::Object>& bounds,
    const base::math::Transformd<base::math::Object, base::math::World>&
        object_to_world,
    std::span<const base::math::Pointd<base::math::World>> eyes) {
  const base::math::Boxd<base::math::World> world = object_to_world(bounds);
  const auto eye = std::ranges::min_element(
      eyes, {},
      [&world](const base::math::Pointd<base::math::World>& position) {
        return DistanceToBox(position, world);
      });
  const base::quantity::Meters<double> distance = DistanceToBox(*eye, world);
  // The scale is computed, so two instances of one scale, turned differently,
  // may differ in its last digits. A float drops those digits.
  const auto largest_scale =
      static_cast<float>(base::math::LargestScale(object_to_world));
  return {
      .viewpoint = {.object_to_world = object_to_world, .eye = *eye},
      .apparent_distance = MeasuredDistance(scale, distance) /
                           static_cast<double>(largest_scale),
      .distance = distance,
  };
}

}  // namespace

Pixels<double> PixelLength(const ImageScale& scale,
                           const base::math::Pointd<base::math::World>& eye,
                           const base::math::Pointd<base::math::World>& from,
                           const base::math::Pointd<base::math::World>& until) {
  // The nearer end keeps the segment from being underestimated.
  const base::quantity::Meters<double> nearer(
      std::min(Length(from - eye), Length(until - eye)));
  return scale.pixels_per_unit *
         (base::quantity::Meters<double>(Length(until - from)) /
          MeasuredDistance(scale, nearer));
}

SegmentCount EdgeRate(Pixels<double> length, Pixels<double> dicing_rate) {
  const double segments = std::ceil(length / dicing_rate);
  // NaN and infinite lengths are cut the most. A segment at the eye has one.
  if (!(segments < static_cast<double>(kMaxEdgeRate.Value()))) {
    return kMaxEdgeRate;
  }
  return SegmentCount(
      std::max(static_cast<std::uint32_t>(std::max(segments, 1.0)), 1U));
}

Viewpoint LargestViewpoint(
    const ImageScale& scale, std::span<const contract::prim::Float3> points,
    std::span<const std::span<
        const base::math::Transformd<base::math::Object, base::math::World>>>
        instances,
    std::span<const base::math::Pointd<base::math::World>> eyes) {
  Candidate largest;
  if (eyes.empty()) {
    return largest.viewpoint;
  }
  largest.viewpoint.eye = eyes.front();
  // One box in object space serves every instance. Only the transform
  // differs between instances.
  const base::math::Boxd<base::math::Object> bounds = BoundsOf(points);
  for (const base::math::Transformd<base::math::Object, base::math::World>&
           object_to_world : instances | std::views::join) {
    const Candidate candidate =
        ClosestEye(scale, bounds, object_to_world, eyes);
    if (IsLarger(candidate, largest)) {
      largest = candidate;
    }
  }
  return largest.viewpoint;
}

}  // namespace umbra::render::frontend::subdivision

namespace umbra::render::frontend::subdivision {
namespace {

// The pixels per meter of the aperture of `camera` on `image`, R / A. The
// aperture is first fitted to the image's aspect ratio. Pixels that are not
// square give one value along the width and another along the height. The
// larger counts, so that no axis shows facets. The value is 0 when neither
// axis has an aperture.
double PixelsPerMeter(const scene::Camera& camera,
                      const contract::product::Image& image) {
  const contract::product::ConformedAperture conformed =
      contract::product::ConformAperture(
          camera.aperture, image.resolution,
          static_cast<double>(image.pixel_aspect_ratio),
          image.aspect_ratio_conform_policy);
  double pixels = 0.0;
  for (std::size_t axis = 0; axis < 2; ++axis) {
    const base::quantity::Meters<double> aperture = conformed.aperture.at(axis);
    if (aperture > base::quantity::Meters<double>()) {
      pixels = std::max(pixels, static_cast<double>(image.resolution.at(axis)) /
                                    aperture.Value());
    }
  }
  return pixels;
}

// How `images` scale a length seen through `camera`. The scale is the most
// pixels per meter of aperture of any image. A perspective camera multiplies
// it by the focal length.
ImageScale ImageScaleOf(const scene::Camera& camera,
                        std::span<const contract::product::Image> images) {
  double pixels = 0.0;
  for (const contract::product::Image& image : images) {
    pixels = std::max(pixels, PixelsPerMeter(camera, image));
  }
  // A ray at a small angle θ off the axis meets the film at f · tan θ, which
  // is about f · θ. So one radian covers f meters of film.
  const bool perspective = camera.projection == scene::Projection::kPerspective;
  return {
      .projection = camera.projection,
      .pixels_per_unit = Pixels<double>(
          perspective ? pixels * camera.focal_length.Value() : pixels),
      .near = camera.clipping_range.at(0),
  };
}

}  // namespace

DicingView DicingViewOf(const scene::Camera& camera,
                        std::span<const contract::product::Image> images,
                        Pixels<double> rate) {
  DicingView view{
      .scale = ImageScaleOf(camera, images),
      .eyes = {},
      .rate = rate,
  };
  for (const base::math::Transformd<base::math::Camera, base::math::World>&
           camera_to_world : camera.camera_to_world) {
    // The eye is where the transform carries the camera's origin.
    view.eyes.push_back(
        camera_to_world(base::math::Pointd<base::math::Camera>()));
  }
  return view;
}

}  // namespace umbra::render::frontend::subdivision
