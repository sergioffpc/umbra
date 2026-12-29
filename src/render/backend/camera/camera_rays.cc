// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The host's half of the camera. It makes the camera model that a render
// product's rays come from, and the camera's projection to NDC, which the
// product's file records.
//
// include/umbra/render/backend/camera/camera_rays.h explains the camera's rays,
// and include/umbra/render/backend/camera/camera_model.h how the film, the
// focal length and the f-number give the screen window and the lens.
//
// MakeCameraModel:
// 1. Make the screen window:
//    a. Conform the camera's aperture, the size of its film, to the image's
//       aspect ratio (include/umbra/contract/product/image.h).
//    b. Shift it by the aperture offset.
//    c. For a perspective camera, divide it by the focal length. That takes the
//       film to the plane at a distance of 1.
// 2. Copy the clipping range, the motion blur switch and the exposure scale.
// 3. Find how far through the shutter the frame's own instant lies:
//
//      −open / (close − open)
//
//    open and close count frames from the frame. A shutter from −0.25 to 0.75
//    gives 0.25.
// 4. Give the model the lens's radius, F / (2N), and the focus distance. A
//    camera that is a pinhole keeps a radius of 0.
// 5. Convert the first kMaxCameraSamples camera-to-world transforms to float.
//
// CameraToNdc. NDC says where a point lies in the image, from 0 to 1 across,
// down and in depth (include/umbra/base/math/spaces.h). A projection is a
// matrix of 4 × 4 numbers. It turns a point into x', y', z' and w, and then
// divides the first three by w (include/umbra/base/math/projection.h).
// CameraToNdc takes these steps:
//
// 1. Compute the same screen window, in double.
// 2. Choose w. A perspective camera divides by the depth of the point, so
//    w = −z, since the camera looks along −Z. An orthographic camera divides by
//    nothing, so w = 1.
// 3. Fill in the numbers that take three ranges to [0, 1]:
//    - x, from the window's left edge to its right edge;
//    - y, from the window's top to its bottom;
//    - depth, from the near plane to the far plane.
//
// Each range starts at an edge that is seldom 0, so its start is subtracted.
// The orthographic camera subtracts it in the matrix's last row, which adds
// fixed amounts. The perspective camera's x' and y' are still to be divided by
// −z. So the start has to be multiplied by −z first, and goes in the row that z
// multiplies.
//
// Depth in a perspective camera. The divide by −z acts on the depth too, so the
// depth in NDC does not grow evenly. For a near plane at 1 m and a far plane at
// 3 m:
//
//   distance      1 m     1.5 m     2 m      3 m
//   NDC depth     0       0.5       0.75     1

#include "umbra/render/backend/camera/camera_rays.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "umbra/base/math/plane.h"
#include "umbra/base/math/projection.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"
#include "umbra/render/backend/camera/camera_model.h"

namespace umbra::render::backend::camera {
namespace {

// How far through `shutter` the frame's own instant lies, from 0 at its open to
// 1 at its close. This is the one place where a time in frames becomes a
// fraction of the shutter (include/umbra/base/quantity/shutter_time.h). A frame
// outside the shutter takes the nearer end. A shutter that lasts no time gives
// 0.
base::quantity::ShutterFraction FrameTime(
    const contract::product::Shutter& shutter) {
  const base::quantity::FrameOffset frame;
  const base::quantity::FrameOffset span = shutter.close - shutter.open;
  return span > base::quantity::FrameOffset()
             ? base::quantity::ShutterFraction(static_cast<float>(
                   std::clamp((frame - shutter.open) / span, 0.0, 1.0)))
             : base::quantity::ShutterFraction();
}

// A screen window, in screen space.
struct ScreenWindow {
  // The window's bottom left corner.
  base::math::Point2f<base::math::Screen> min;
  // The window's width and height.
  base::math::Vector2f<base::math::Screen> size;
};

// The screen window of `camera` over `image`. It has no unit for a perspective
// camera, and is in meters for an orthographic one. So its coordinates are
// plain numbers. A perspective camera with a focal length of 0 counts as one of
// 1 m, so the code never divides by 0.
ScreenWindow ScreenWindowOf(const contract::prim::Camera& camera,
                            const contract::product::Image& image) {
  const contract::product::ConformedAperture conformed =
      contract::product::ConformAperture(
          camera.aperture, image.resolution,
          static_cast<double>(image.pixel_aspect_ratio),
          image.aspect_ratio_conform_policy);
  const double scale =
      camera.projection == contract::prim::Projection::kPerspective &&
              camera.focal_length > base::quantity::Meters<double>()
          ? 1.0 / camera.focal_length.Value()
          : 1.0;
  const auto scaled = [scale](base::quantity::Meters<double> length) {
    return static_cast<float>(scale * length.Value());
  };
  const base::quantity::Meters<double> width = conformed.aperture.at(0);
  const base::quantity::Meters<double> height = conformed.aperture.at(1);
  return {
      .min =
          {
              scaled(camera.aperture_offset.at(0) - (0.5 * width)),
              scaled(camera.aperture_offset.at(1) - (0.5 * height)),
          },
      .size = {scaled(width), scaled(height)},
  };
}

// Gives `model` the radius and the focus distance of the lens of `camera`. In
// the cases where the lens is a pinhole
// (include/umbra/render/backend/camera/camera_model.h), it leaves `model`
// alone, with its radius of 0.
void SetLens(const contract::prim::Camera& camera,
             contract::product::DepthOfField depth_of_field,
             CameraModel& model) {
  if (camera.projection == contract::prim::Projection::kPerspective &&
      depth_of_field == contract::product::DepthOfField::kEnabled &&
      camera.f_stop > 0.0 &&
      camera.focus_distance > base::quantity::Meters<double>()) {
    model.lens_radius = base::quantity::Meters<float>(camera.focal_length /
                                                      (2.0 * camera.f_stop));
    model.focus_distance = base::quantity::Meters<float>(camera.focus_distance);
  }
}

// A camera's screen window and clipping range: the three ranges that
// CameraToNdc takes to [0, 1].
struct ScreenDepth {
  // The window's left edge. For a perspective camera, it is an x divided by a
  // depth, −z, and has no unit. For an orthographic camera, it is in meters. It
  // may have any sign, and is negative when the camera's axis goes through the
  // window.
  double min_x = 0.0;
  // The window's bottom edge, with y up, in the units of min_x. It may have
  // any sign.
  double min_y = 0.0;
  // The window's width, in the units of min_x. It is positive.
  // NOLINTNEXTLINE(custom-umbra-unit-geometry): its unit is the projection's.
  double width = 1.0;
  // The window's height, in the units of min_x. It is positive.
  // NOLINTNEXTLINE(custom-umbra-unit-geometry): its unit is the projection's.
  double height = 1.0;
  // The near clipping distance, along the camera's −Z axis, at NDC depth
  // 0. It is not negative.
  base::quantity::Meters<double> near{0.0};
  // The far clipping distance, along the camera's −Z axis, at NDC depth
  // 1. It lies beyond near, or DepthOf treats the range as empty.
  base::quantity::Meters<double> far{1.0};
};

// The span of `window`'s clipping range, far − near. An empty range gives
// 1 m, so the projection never divides by 0.
base::quantity::Meters<double> DepthOf(const ScreenDepth& window) {
  return window.far > window.near ? window.far - window.near
                                  : base::quantity::Meters<double>(1.0);
}

// The projection to NDC of an orthographic camera. Each range has its start
// subtracted, and is divided by its length. NDC's y runs down, so it counts
// from the window's top, at min_y + height:
//
//   x' = (x − min_x) / width
//   y' = (min_y + height − y) / height
//   z' = (−z − near) / depth
//   w  = 1
base::math::Projectiond<base::math::Camera> OrthographicToNdc(
    const ScreenDepth& window) {
  // The projection holds plain numbers, here of meters.
  const double depth = DepthOf(window).Value();
  const double scale_x = 1.0 / window.width;
  const double scale_y = -1.0 / window.height;
  const double scale_z = -1.0 / depth;
  const double shift_x = -window.min_x / window.width;
  const double shift_y = (window.min_y + window.height) / window.height;
  const double shift_z = -window.near.Value() / depth;
  const std::array<double, 16> numbers{
      scale_x, 0.0,     0.0,     0.0,  //
      0.0,     scale_y, 0.0,     0.0,  //
      0.0,     0.0,     scale_z, 0.0,  //
      shift_x, shift_y, shift_z, 1.0,
  };
  return base::math::Projectiond<base::math::Camera>::FromRows(numbers);
}

// The projection to NDC of a perspective camera. Let q = −z be the point's
// distance along the camera's axis. The point is seen through the window at
// (x / q, y / q). Then x and y go to [0, 1] as an orthographic camera's do, and
// w = q:
//
//   x' / w = (x / q − min_x) / width
//   y' / w = (min_y + height − y / q) / height
//   z' / w = far (q − near) / ((far − near) q)
//
// So z' / w is 0 at q = near and 1 at q = far.
base::math::Projectiond<base::math::Camera> PerspectiveToNdc(
    const ScreenDepth& window) {
  // The projection holds plain numbers, here of meters.
  const double depth = DepthOf(window).Value();
  const double scale_x = 1.0 / window.width;
  const double scale_y = -1.0 / window.height;
  const double scale_z = -window.far.Value() / depth;
  const double shift_x = window.min_x / window.width;
  const double shift_y = -(window.min_y + window.height) / window.height;
  const double shift_z = -window.far.Value() * window.near.Value() / depth;
  const std::array<double, 16> numbers{
      scale_x, 0.0,     0.0,     0.0,   //
      0.0,     scale_y, 0.0,     0.0,   //
      shift_x, shift_y, scale_z, -1.0,  //
      0.0,     0.0,     shift_z, 0.0,
  };
  return base::math::Projectiond<base::math::Camera>::FromRows(numbers);
}

}  // namespace

CameraModel MakeCameraModel(const contract::prim::Camera& camera,
                            const contract::product::FrameParameters& frame) {
  const ScreenWindow screen = ScreenWindowOf(camera, frame.image);
  CameraModel model{
      .projection = camera.projection,
      .camera_to_world = {},
      .samples = base::quantity::MotionSampleCount(1),
      .resolution =
          {
              static_cast<float>(frame.image.resolution.at(0)),
              static_cast<float>(frame.image.resolution.at(1)),
          },
      .screen_min = screen.min,
      .screen_size = screen.size,
      .lens_radius = {},
      .focus_distance = {},
      .near = base::quantity::Meters<float>(camera.clipping_range.at(0)),
      .far = base::quantity::Meters<float>(camera.clipping_range.at(1)),
      .motion_blur = frame.motion_blur,
      .frame_time = FrameTime(frame.shutter),
      .exposure_scale = camera.exposure_scale,
  };
  SetLens(camera, frame.depth_of_field, model);
  const std::span<
      const base::math::Transformd<base::math::Camera, base::math::World>>
      transforms = camera.camera_to_world.first(
          std::min(camera.camera_to_world.size(), kMaxCameraSamples));
  // The render data's transforms are in double. Device code reads float.
  std::ranges::transform(
      transforms, model.camera_to_world.begin(),
      [](const base::math::Transformd<base::math::Camera, base::math::World>&
             transform) {
        return base::math::Transformf<base::math::Camera, base::math::World>(
            transform);
      });
  model.samples = base::quantity::MotionSampleCount(
      static_cast<std::uint32_t>(std::max<std::size_t>(transforms.size(), 1)));
  return model;
}

base::math::Projectiond<base::math::Camera> CameraToNdc(
    const contract::prim::Camera& camera,
    const contract::product::Image& image) {
  const ScreenWindow screen = ScreenWindowOf(camera, image);
  const ScreenDepth window{
      .min_x = static_cast<double>(screen.min.x()),
      .min_y = static_cast<double>(screen.min.y()),
      .width = static_cast<double>(screen.size.x()),
      .height = static_cast<double>(screen.size.y()),
      .near = camera.clipping_range.at(0),
      .far = camera.clipping_range.at(1),
  };
  return camera.projection == contract::prim::Projection::kOrthographic
             ? OrthographicToNdc(window)
             : PerspectiveToNdc(window);
}

}  // namespace umbra::render::backend::camera
