// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The host's half of the camera. It makes the camera model that a render
// product's rays come from (include/umbra/camera/camera_model.h). It also
// makes the camera's projection to NDC, which the product's file records.
//
// include/umbra/camera/camera_rays.h explains the camera model: the
// pinhole, the thin lens, the orthographic camera, the screen window, the
// clipping range and the camera's motion. include/umbra/device/image.h
// explains how the aperture is conformed.
//
// MakeCameraModel:
// 1. Make the screen window:
//    a. Conform the camera's aperture to the image's aspect ratio.
//    b. Shift the aperture by the aperture offset.
//    c. For a perspective camera, divide the aperture by the focal length.
//       That moves the film to the plane z = −1.
// 2. Copy the clipping range, the motion blur switch and the exposure
//    scale.
// 3. Compute the frame's time within the shutter, −open / (close − open),
//    clamped to the shutter.
// 4. Give the model a lens of radius F / (2N) and the focus distance. That
//    needs a product that renders depth of field, and a perspective camera
//    with a positive f-number and focus distance. Otherwise the lens is a
//    pinhole.
// 5. Convert the first kMaxCameraSamples camera-to-world transforms to
//    float.
//
// CameraToNdc:
// 1. Compute the same screen window, in double.
// 2. Build the projection, for row vectors, from camera space to OpenEXR's
//    NDC. It maps three ranges onto [0, 1]:
//    - x, from the window's left edge to its right edge;
//    - y, from the window's top to its bottom;
//    - depth, from the near plane to the far plane.
// 3. Place the window's offsets by the projection:
//    - A perspective camera divides by w = −z. So its rows put −z in w, and
//      the window's offsets in the row that z multiplies.
//    - An orthographic camera keeps w = 1, and puts the offsets in the
//      translation row.

#include "umbra/camera/camera_rays.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "umbra/camera/camera_model.h"
#include "umbra/core/quantity.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/image.h"
#include "umbra/device/render_data.h"
#include "umbra/math/plane.h"
#include "umbra/math/projection.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"

namespace umbra::camera {
namespace {

// When the frame is within `shutter`, from 0 when it opens to 1 when it
// closes. A frame outside the shutter takes the nearer end. A shutter that
// spans no interval gives 0.
float FrameTime(const device::Shutter& shutter) {
  const double span = shutter.close - shutter.open;
  return span > 0.0
             ? static_cast<float>(std::clamp(-shutter.open / span, 0.0, 1.0))
             : 0.0F;
}

// A screen window, in screen space.
struct ScreenWindow {
  // The window's bottom left corner.
  math::Point2f<math::Screen> min;
  // The window's width and height.
  math::Vector2f<math::Screen> size;
};

// The screen window of `camera` over `image`. For a perspective camera, the
// window lies on the plane at a distance of 1. For an orthographic camera,
// the window is in meters. The unit depends on the projection, so the
// coordinates are plain numbers. A perspective camera with no focal length
// counts as one of focal length 1 m, so the window stays finite.
ScreenWindow ScreenWindowOf(const device::Camera& camera,
                            const device::Image& image) {
  const device::ConformedAperture conformed =
      device::ConformAperture(camera.aperture, image.resolution,
                              static_cast<double>(image.pixel_aspect_ratio),
                              image.aspect_ratio_conform_policy);
  const double scale = camera.projection == device::Projection::kPerspective &&
                               camera.focal_length > core::Meters<double>()
                           ? 1.0 / camera.focal_length.Value()
                           : 1.0;
  const auto scaled = [scale](core::Meters<double> length) {
    return static_cast<float>(scale * length.Value());
  };
  const core::Meters<double> width = conformed.aperture.at(0);
  const core::Meters<double> height = conformed.aperture.at(1);
  return {
      .min =
          {
              scaled(camera.aperture_offset.at(0) - (0.5 * width)),
              scaled(camera.aperture_offset.at(1) - (0.5 * height)),
          },
      .size = {scaled(width), scaled(height)},
  };
}

// Gives `model` the lens of `camera`, when the product renders depth of
// field. The lens's radius is r = F / (2N), half the opening's diameter
// F / N. The lens also takes the focus distance. A model that SetLens
// leaves alone keeps its pinhole.
void SetLens(const device::Camera& camera, device::DepthOfField depth_of_field,
             CameraModel& model) {
  if (camera.projection == device::Projection::kPerspective &&
      depth_of_field == device::DepthOfField::kEnabled && camera.f_stop > 0.0 &&
      camera.focus_distance > core::Meters<double>()) {
    model.lens_radius =
        core::Meters<float>(camera.focal_length / (2.0 * camera.f_stop));
    model.focus_distance = core::Meters<float>(camera.focus_distance);
  }
}

// A camera's screen window and clipping range: what CameraToNdc maps onto
// NDC's unit cube. For a perspective camera, the window lies on the plane
// at a distance of 1. The clipping range runs along the camera's axis.
struct ScreenDepth {
  // The window's left edge, the least camera-space x it spans. It is
  // unitless for a perspective camera, a tangent x / −z. It is in meters
  // for an orthographic camera. It has any sign, and is negative when the
  // window straddles the axis.
  double min_x = 0.0;
  // The window's bottom edge, the least camera-space y (+Y up), in the
  // units of min_x. It has any sign.
  double min_y = 0.0;
  // The window's width along camera-space x, in the units of min_x. It is
  // positive.
  // NOLINTNEXTLINE(umbra-unit-geometry): its unit is the projection's.
  double width = 1.0;
  // The window's height along camera-space y, in the units of min_x. It is
  // positive.
  // NOLINTNEXTLINE(umbra-unit-geometry): its unit is the projection's.
  double height = 1.0;
  // The near clipping distance, along the camera's −Z axis, at NDC depth
  // 0. It is not negative.
  core::Meters<double> near{0.0};
  // The far clipping distance, along the camera's −Z axis, at NDC depth
  // 1. It lies beyond near, or DepthOf treats the range as empty.
  core::Meters<double> far{1.0};
};

// The span of `window`'s clipping range, far − near. An empty range gives
// 1 m, so the projection never divides by 0.
core::Meters<double> DepthOf(const ScreenDepth& window) {
  return window.far > window.near ? window.far - window.near
                                  : core::Meters<double>(1.0);
}

// The projection to NDC of an orthographic camera. NDC's y runs down from
// the window's top:
//
//   x' = (x − min_x) / width
//   y' = (min_y + height − y) / height
//   z' = (−z − near) / depth
//   w  = 1
math::Projectiond<math::Camera> OrthographicToNdc(const ScreenDepth& window) {
  // The projection holds plain numbers, here of meters.
  const double depth = DepthOf(window).Value();
  const std::array<double, 16> numbers{
      1.0 / window.width,
      0.0,
      0.0,
      0.0,
      0.0,
      -1.0 / window.height,
      0.0,
      0.0,
      0.0,
      0.0,
      -1.0 / depth,
      0.0,
      -window.min_x / window.width,
      (window.min_y + window.height) / window.height,
      -window.near.Value() / depth,
      1.0,
  };
  return math::Projectiond<math::Camera>::FromRows(numbers);
}

// The projection to NDC of a perspective camera. The camera projects onto
// the plane at a distance of 1, at x / −z and y / −z. w = −z, and z' / w
// runs from 0 at the near plane to 1 at the far one. With q = −z the
// distance along the axis:
//
//   x' / w = (x / q − min_x) / width
//   y' / w = (min_y + height − y / q) / height
//   z' / w = far (q − near) / ((far − near) q)
//
// So z' / w is 0 at q = near and 1 at q = far.
math::Projectiond<math::Camera> PerspectiveToNdc(const ScreenDepth& window) {
  // The projection holds plain numbers, here of meters.
  const double depth = DepthOf(window).Value();
  const std::array<double, 16> numbers{
      1.0 / window.width,
      0.0,
      0.0,
      0.0,
      0.0,
      -1.0 / window.height,
      0.0,
      0.0,
      window.min_x / window.width,
      -(window.min_y + window.height) / window.height,
      -window.far.Value() / depth,
      -1.0,
      0.0,
      0.0,
      -window.far.Value() * window.near.Value() / depth,
      0.0,
  };
  return math::Projectiond<math::Camera>::FromRows(numbers);
}

}  // namespace

CameraModel MakeCameraModel(const device::Camera& camera,
                            const device::FrameParameters& frame) {
  const ScreenWindow screen = ScreenWindowOf(camera, frame.image);
  CameraModel model{
      .projection = camera.projection,
      .camera_to_world = {},
      .samples = 1,
      .resolution =
          {
              static_cast<float>(frame.image.resolution.at(0)),
              static_cast<float>(frame.image.resolution.at(1)),
          },
      .screen_min = screen.min,
      .screen_size = screen.size,
      .lens_radius = {},
      .focus_distance = {},
      .near = core::Meters<float>(camera.clipping_range.at(0)),
      .far = core::Meters<float>(camera.clipping_range.at(1)),
      .motion_blur = frame.motion_blur,
      .frame_time = FrameTime(frame.shutter),
      .exposure_scale = camera.exposure_scale,
  };
  SetLens(camera, frame.depth_of_field, model);
  const std::span<const math::Transformd<math::Camera, math::World>>
      transforms = camera.camera_to_world.first(
          std::min(camera.camera_to_world.size(), kMaxCameraSamples));
  // The render data's transforms are in double. Device code reads float.
  std::ranges::transform(
      transforms, model.camera_to_world.begin(),
      [](const math::Transformd<math::Camera, math::World>& transform) {
        return math::Transformf<math::Camera, math::World>(transform);
      });
  model.samples =
      static_cast<std::uint32_t>(std::max<std::size_t>(transforms.size(), 1));
  return model;
}

math::Projectiond<math::Camera> CameraToNdc(const device::Camera& camera,
                                            const device::Image& image) {
  const ScreenWindow screen = ScreenWindowOf(camera, image);
  const ScreenDepth window{
      .min_x = static_cast<double>(screen.min.x()),
      .min_y = static_cast<double>(screen.min.y()),
      .width = static_cast<double>(screen.size.x()),
      .height = static_cast<double>(screen.size.y()),
      .near = camera.clipping_range.at(0),
      .far = camera.clipping_range.at(1),
  };
  return camera.projection == device::Projection::kOrthographic
             ? OrthographicToNdc(window)
             : PerspectiveToNdc(window);
}

}  // namespace umbra::camera
