// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file computes an edge's length on screen and the closest viewpoint.
// The theory of dicing is in src/delegate/dicing.h.
//
// 1. DicingViewOf conforms the camera's aperture to each image. It takes the
//    most pixels per meter of aperture over both axes and all images. For a
//    perspective camera, it multiplies by the focal length to get pixels
//    per radian. The camera's eyes are the translations of its
//    camera-to-world motion samples.
// 2. ClosestViewpoint bounds the cage's points in object space. It carries
//    the box to world space by each motion sample of each instance's
//    transform. It keeps the transform and eye with the least distance to
//    that box.
// 3. PixelLength divides an edge's length in world space by the distance
//    from the eye to its nearer end, clamped below. It scales the result to
//    pixels.
// 4. EdgeRate turns pixels into a count of segments.

#include "dicing.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <ranges>
#include <span>
#include <vector>

#include "host_copy.h"
#include "umbra/core/quantity.h"
#include "umbra/device/image.h"
#include "umbra/device/render_data.h"
#include "umbra/math/box.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

namespace umbra::delegate::internal::subdivision {
namespace {

// The axis-aligned bounds of `points`, in object space, in meters. Empty
// for no points.
math::Boxd<math::Object> BoundsOf(std::span<const device::Float3> points) {
  math::Boxd<math::Object> box;
  for (const device::Float3& point : points) {
    box.ExtendBy(math::Pointd<math::Object>(point.value));
  }
  return box;
}

// The squared distance from `point` to `box`, in world space, in square
// meters. It is 0 inside the box. Squared distances compare without a square
// root.
// NOLINTNEXTLINE(umbra-unit-geometry): square meters, which are no length.
double SquaredDistance(const math::Pointd<math::World>& point,
                       const math::Boxd<math::World>& box) {
  const math::Vectord<math::World> offset =
      point - math::ClosestPoint(box, point);
  return Dot(offset, offset);
}

// The camera position in `eyes` closest to `bounds` carried by
// `object_to_world`, with that transform. `eyes` is not empty. Sets `least`
// to the squared distance. The box in world space bounds the transformed
// box's corners. So it may be larger than the bounds of the transformed
// points. The distance then errs short, toward finer dicing.
Viewpoint ClosestEye(
    const math::Boxd<math::Object>& bounds,
    const math::Transformd<math::Object, math::World>& object_to_world,
    std::span<const math::Pointd<math::World>> eyes, double& least) {
  const math::Boxd<math::World> world = object_to_world(bounds);
  const auto eye = std::ranges::min_element(
      eyes, {}, [&world](const math::Pointd<math::World>& position) {
        return SquaredDistance(position, world);
      });
  least = SquaredDistance(*eye, world);
  return {.object_to_world = object_to_world, .eye = *eye};
}

}  // namespace

// NOLINTNEXTLINE(umbra-unit-geometry): in pixels.
double PixelLength(const ImageScale& scale,
                   const math::Pointd<math::World>& eye,
                   const math::Pointd<math::World>& from,
                   const math::Pointd<math::World>& until) {
  const double length = Length(until - from);
  if (scale.projection == device::Projection::kOrthographic) {
    return length * scale.pixels_per_unit;
  }
  // The nearer end keeps the segment from being underestimated. The near
  // plane, or else the least positive double, keeps d above 0.
  const double distance = std::max({
      std::min(Length(from - eye), Length(until - eye)),
      scale.near.Value(),
      std::numeric_limits<double>::min(),
  });
  return length / distance * scale.pixels_per_unit;
}

std::uint32_t EdgeRate(double pixels, double dicing_rate) {
  const double segments = std::ceil(pixels / dicing_rate);
  // NaN and infinite lengths are cut the most. A segment at the eye has one.
  if (!(segments < static_cast<double>(kMaxEdgeRate))) {
    return kMaxEdgeRate;
  }
  return std::max(static_cast<std::uint32_t>(std::max(segments, 1.0)), 1U);
}

Viewpoint ClosestViewpoint(
    std::span<const device::Float3> points,
    std::span<
        const std::span<const math::Transformd<math::Object, math::World>>>
        instances,
    std::span<const math::Pointd<math::World>> eyes) {
  Viewpoint closest;
  if (eyes.empty()) {
    return closest;
  }
  closest.eye = eyes.front();
  // One box in object space serves every instance. Only the transform
  // differs between instances.
  const math::Boxd<math::Object> bounds = BoundsOf(points);
  double least = std::numeric_limits<double>::infinity();
  for (const math::Transformd<math::Object, math::World>& object_to_world :
       instances | std::views::join) {
    double squared = 0.0;
    const Viewpoint viewpoint =
        ClosestEye(bounds, object_to_world, eyes, squared);
    if (squared < least) {
      least = squared;
      closest = viewpoint;
    }
  }
  return closest;
}

}  // namespace umbra::delegate::internal::subdivision

namespace umbra::delegate::internal {
namespace {

// The pixels per meter of the aperture of `camera` on `image`, R / A. The
// aperture first conforms to the image's aspect ratio. The value is the
// larger of the width's and the height's. So a non-square pixel aspect
// still dices to its denser axis. The value is 0 when neither axis has an
// aperture.
double PixelsPerMeter(const host::Camera& camera, const device::Image& image) {
  const device::ConformedAperture conformed =
      device::ConformAperture(camera.aperture, image.resolution,
                              static_cast<double>(image.pixel_aspect_ratio),
                              image.aspect_ratio_conform_policy);
  double pixels = 0.0;
  for (std::size_t axis = 0; axis < 2; ++axis) {
    const core::Meters<double> aperture = conformed.aperture.at(axis);
    if (aperture > core::Meters<double>()) {
      pixels = std::max(pixels, static_cast<double>(image.resolution.at(axis)) /
                                    aperture.Value());
    }
  }
  return pixels;
}

// How `images` scale a length seen through `camera`. The scale is the most
// pixels per meter of aperture of any image. A perspective camera multiplies
// it by the focal length.
subdivision::ImageScale ImageScaleOf(const host::Camera& camera,
                                     std::span<const device::Image> images) {
  double pixels = 0.0;
  for (const device::Image& image : images) {
    pixels = std::max(pixels, PixelsPerMeter(camera, image));
  }
  // A perspective camera's aperture spans its focal length per radian. A ray
  // at angle θ off the axis meets the film at f · tan θ ≈ f · θ.
  const bool perspective = camera.projection == host::Projection::kPerspective;
  return {
      .projection = camera.projection,
      .pixels_per_unit =
          perspective ? pixels * camera.focal_length.Value() : pixels,
      .near = camera.clipping_range.at(0),
  };
}

}  // namespace

DicingView DicingViewOf(const host::Camera& camera,
                        std::span<const device::Image> images, double rate) {
  DicingView view{
      .scale = ImageScaleOf(camera, images),
      .eyes = {},
      .rate = rate,
  };
  for (const math::Transformd<math::Camera, math::World>& camera_to_world :
       camera.camera_to_world) {
    // The eye is where the transform carries the camera's origin.
    view.eyes.push_back(camera_to_world(math::Pointd<math::Camera>()));
  }
  return view;
}

}  // namespace umbra::delegate::internal
