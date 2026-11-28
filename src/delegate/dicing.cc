// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors

#include "dicing.h"

#include <Imath/ImathBox.h>
#include <Imath/ImathBoxAlgo.h>
#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <ranges>
#include <span>
#include <vector>

#include "host_copy.h"
#include "umbra/device/image.h"
#include "umbra/device/render_data.h"

namespace umbra::delegate::internal::subdivision {
namespace {

// The bounds of `points`, in object space.
Imath::Box3d BoundsOf(std::span<const device::Float3> points) {
  Imath::Box3d box;
  for (const device::Float3& point : points) {
    box.extendBy(Imath::V3d(point.value));
  }
  return box;
}

// The squared distance from `point` to `box`: 0 inside it.
double SquaredDistance(const Imath::V3d& point, const Imath::Box3d& box) {
  return (point - Imath::closestPointInBox(point, box)).length2();
}

// Of every position of the camera in `eyes`, which isn't empty, the one
// closest to `bounds` through `object_to_world`.
Viewpoint ClosestEye(const Imath::Box3d& bounds,
                     const Imath::M44d& object_to_world,
                     std::span<const Imath::V3d> eyes, double& least) {
  const Imath::Box3d world = Imath::affineTransform(bounds, object_to_world);
  const auto eye =
      std::ranges::min_element(eyes, {}, [&world](const Imath::V3d& position) {
        return SquaredDistance(position, world);
      });
  least = SquaredDistance(*eye, world);
  return {.object_to_world = object_to_world, .eye = *eye};
}

}  // namespace

double PixelLength(const ImageScale& scale, const Imath::V3d& eye,
                   const Imath::V3d& from, const Imath::V3d& until) {
  const double length = (until - from).length();
  if (scale.projection == device::Projection::kOrthographic) {
    return length * scale.pixels_per_unit;
  }
  const double distance = std::max({
      std::min((from - eye).length(), (until - eye).length()),
      scale.near,
      std::numeric_limits<double>::min(),
  });
  return length / distance * scale.pixels_per_unit;
}

std::uint32_t EdgeRate(double pixels, double dicing_rate) {
  const double segments = std::ceil(pixels / dicing_rate);
  // NaN and infinite lengths, as a segment at the eye has, are cut the most.
  if (!(segments < static_cast<double>(kMaxEdgeRate))) {
    return kMaxEdgeRate;
  }
  return std::max(static_cast<std::uint32_t>(std::max(segments, 1.0)), 1U);
}

Viewpoint ClosestViewpoint(
    std::span<const device::Float3> points,
    std::span<const std::span<const Imath::M44d>> instances,
    std::span<const Imath::V3d> eyes) {
  Viewpoint closest;
  if (eyes.empty()) {
    return closest;
  }
  closest.eye = eyes.front();
  const Imath::Box3d bounds = BoundsOf(points);
  double least = std::numeric_limits<double>::infinity();
  for (const Imath::M44d& object_to_world : instances | std::views::join) {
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

// The pixels per unit of length of the aperture of `camera` on `image`:
// the larger of its width's and its height's.
double PixelsPerAperture(const host::Camera& camera,
                         const device::Image& image) {
  const device::ConformedAperture conformed =
      device::ConformAperture(camera.aperture, image.resolution,
                              static_cast<double>(image.pixel_aspect_ratio),
                              image.aspect_ratio_conform_policy);
  double pixels = 0.0;
  for (std::size_t axis = 0; axis < 2; ++axis) {
    const double aperture = conformed.aperture.at(axis);
    if (aperture > 0.0) {
      pixels = std::max(
          pixels, static_cast<double>(image.resolution.at(axis)) / aperture);
    }
  }
  return pixels;
}

// How `images` scale a length seen through `camera`.
subdivision::ImageScale ImageScaleOf(const host::Camera& camera,
                                     std::span<const device::Image> images) {
  double pixels = 0.0;
  for (const device::Image& image : images) {
    pixels = std::max(pixels, PixelsPerAperture(camera, image));
  }
  // A perspective camera's aperture spans its focal length per radian.
  const bool perspective = camera.projection == host::Projection::kPerspective;
  return {
      .projection = camera.projection,
      .pixels_per_unit = perspective ? pixels * camera.focal_length : pixels,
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
  for (const Imath::M44d& camera_to_world : camera.camera_to_world) {
    view.eyes.push_back(camera_to_world.translation());
  }
  return view;
}

}  // namespace umbra::delegate::internal
