// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The rays a camera casts through the pixels of a render product. The host
// makes a camera model once per product, from the camera and the frame
// parameters; GenerateRay, single-source, turns a pixel and its samples into
// a ray in world space, on the hot path, without allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md).

#ifndef UMBRA_DEVICE_CAMERA_RAYS_H_
#define UMBRA_DEVICE_CAMERA_RAYS_H_

#include <Imath/ImathFun.h>
#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <numbers>

#include "umbra/core/safety.h"
#include "umbra/device/image.h"
#include "umbra/device/pixel_filter.h"
#include "umbra/device/render_data.h"
#include "umbra/device/single_source.h"
#include "umbra/device/transforms.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// device.h: host code only.
struct FrameParameters;

// The most motion samples of a camera's transform a camera model holds.
inline constexpr std::size_t kMaxCameraSamples = 16;

// A camera as GenerateRay reads it, for one render product.
struct CameraModel {
  Projection projection = Projection::kPerspective;
  // The camera-to-world transform, for row vectors, one per motion sample,
  // equally spaced over the shutter: `samples` of them.
  std::array<Imath::M44f, kMaxCameraSamples> camera_to_world{};
  std::uint32_t samples = 1;
  // The resolution of the image: its width and height in pixels.
  Imath::V2f resolution{0.0F};
  // The bottom left of the screen window, in camera space, and its size: on
  // the plane at a distance of 1 for a perspective camera, in meters for an
  // orthographic one.
  Imath::V2f screen_min{0.0F};
  Imath::V2f screen_size{0.0F};
  // The lens's radius, in meters, and the distance in focus: 0 for a
  // pinhole.
  float lens_radius = 0.0F;
  float focus_distance = 0.0F;
  // The clipping range, in meters along the camera's axis.
  float near = 0.0F;
  float far = 0.0F;
  MotionBlur motion_blur = MotionBlur::kEnabled;
  // When the frame is, from 0 when the shutter opens to 1 when it closes:
  // the time of every ray without motion blur.
  float frame_time = 0.0F;
};

// The camera model of `camera` for the product `frame` renders: its aperture
// conformed to the image, and its lens a pinhole without depth of field or
// with an f-number of 0. It keeps the first kMaxCameraSamples motion
// samples.
[[nodiscard]] CameraModel MakeCameraModel(const Camera& camera,
                                          const FrameParameters& frame);

// The projection of `camera`, its aperture conformed to `image`, from its
// own space to the NDC of OpenEXR's worldToNDC: the screen window from
// (0, 0) at its top left to (1, 1) at its bottom right, once divided by w,
// and the clipping range from 0 to 1 in z. For row vectors, as every
// transform is.
[[nodiscard]] Imath::M44d CameraToNdc(const Camera& camera, const Image& image);

// The samples, from 0 to 1, that a camera ray takes.
struct CameraSamples {
  // Its offset from its pixel's center, in pixels, x to the right and y
  // down, from the pixel filter.
  Imath::V2f filter{0.0F};
  // Where it leaves the lens.
  Imath::V2f lens{0.0F};
  // When it is cast, within the shutter.
  float time = 0.0F;
};

// A ray in world space, in meters, with a direction of unit length.
struct CameraRay {
  Imath::V3f origin{0.0F};
  Imath::V3f direction{0.0F};
  // The distances along it within the clipping range.
  float t_min = 0.0F;
  float t_max = 0.0F;
  // When it is cast, from 0 when the shutter opens to 1 when it closes.
  float time = 0.0F;
};

namespace camera_rays_internal {

// The point of the unit disk at `uniform`, by Shirley and Chiu's concentric
// mapping.
UMBRA_HOST_DEVICE inline Imath::V2f ConcentricDisk(const Imath::V2f& uniform)
    UMBRA_NONBLOCKING {
  constexpr float kQuarterPi = 0.25F * std::numbers::pi_v<float>;
  const float across = (2.0F * uniform.x) - 1.0F;
  const float down = (2.0F * uniform.y) - 1.0F;
  if (across == 0.0F && down == 0.0F) {
    return Imath::V2f(0.0F);
  }
  const bool wide = std::fabs(across) > std::fabs(down);
  const float radius = wide ? across : down;
  const float angle =
      wide ? kQuarterPi * (down / across)
           : (2.0F * kQuarterPi) - (kQuarterPi * (across / down));
  return {radius * std::cos(angle), radius * std::sin(angle)};
}

// The camera-to-world transform of `model` at `time`, from 0 to 1.
UMBRA_HOST_DEVICE inline Imath::M44f CameraToWorld(
    const CameraModel& model, float time) UMBRA_NONBLOCKING {
  if (model.samples <= 1) {
    return model.camera_to_world.front();
  }
  const float position = time * static_cast<float>(model.samples - 1);
  const std::uint32_t last = model.samples - 2;
  const auto floor = static_cast<std::uint32_t>(std::fmax(position, 0.0F));
  const std::uint32_t index = floor < last ? floor : last;
  // Device code has no at(); the index stays below `samples`.
  const auto* const before = std::next(model.camera_to_world.begin(), index);
  return Imath::lerp(*before, *std::next(before),
                     position - static_cast<float>(index));
}

// The point of the screen window, in camera space, that the sample of
// `filter` at the pixel at `column` and `row` sees.
UMBRA_HOST_DEVICE inline Imath::V2f ScreenPoint(
    const CameraModel& model, std::int32_t column, std::int32_t row,
    const Imath::V2f& filter) UMBRA_NONBLOCKING {
  // The sample's NDC: y up from the bottom.
  const float ndc_x =
      (static_cast<float>(column) + 0.5F + filter.x) / model.resolution.x;
  const float ndc_y =
      1.0F - ((static_cast<float>(row) + 0.5F + filter.y) / model.resolution.y);
  return {
      model.screen_min.x + (ndc_x * model.screen_size.x),
      model.screen_min.y + (ndc_y * model.screen_size.y),
  };
}

// A ray in camera space, its direction of any length.
struct LocalRay {
  Imath::V3f origin{0.0F};
  Imath::V3f direction{0.0F};
};

// The ray in camera space through `screen`, from the point of the lens at
// `lens`.
UMBRA_HOST_DEVICE inline LocalRay CameraSpaceRay(
    const CameraModel& model, const Imath::V2f& screen,
    const Imath::V2f& lens) UMBRA_NONBLOCKING {
  if (model.projection == Projection::kOrthographic) {
    return {
        .origin = {screen.x, screen.y, 0.0F},
        .direction = {0.0F, 0.0F, -1.0F},
    };
  }
  const Imath::V3f pinhole(screen.x, screen.y, -1.0F);
  if (model.lens_radius <= 0.0F) {
    return {.origin = Imath::V3f(0.0F), .direction = pinhole};
  }
  const Imath::V2f disk = ConcentricDisk(lens);
  const Imath::V3f origin(model.lens_radius * disk.x,
                          model.lens_radius * disk.y, 0.0F);
  // Towards where the pinhole ray meets the plane in focus.
  return {
      .origin = origin,
      .direction = (model.focus_distance * pinhole) - origin,
  };
}

}  // namespace camera_rays_internal

// The ray `model` casts through the pixel at `column` and `row` of its image,
// with `samples`: through the point the filter offsets from the pixel's
// center, from the point of the lens the lens samples give towards the plane
// in focus, at the time within the shutter the time sample gives, or at the
// frame's without motion blur.
UMBRA_HOST_DEVICE [[nodiscard]] inline CameraRay GenerateRay(
    const CameraModel& model, std::int32_t column, std::int32_t row,
    const CameraSamples& samples) UMBRA_NONBLOCKING {
  using camera_rays_internal::CameraSpaceRay;
  using camera_rays_internal::CameraToWorld;
  using camera_rays_internal::LocalRay;
  using camera_rays_internal::ScreenPoint;
  const LocalRay local = CameraSpaceRay(
      model, ScreenPoint(model, column, row, samples.filter), samples.lens);
  const Imath::V3f direction = local.direction.normalized();
  const float time = model.motion_blur == MotionBlur::kEnabled
                         ? samples.time
                         : model.frame_time;
  const Imath::M44f camera_to_world = CameraToWorld(model, time);
  Imath::V3f world_direction(0.0F);
  camera_to_world.multDirMatrix(direction, world_direction);
  const float scale = world_direction.length();
  // The clipping planes are across the camera's axis, from its origin.
  const float axial = -direction.z;
  return {
      .origin = TransformPoint(camera_to_world, local.origin),
      .direction = (1.0F / scale) * world_direction,
      .t_min = scale * model.near / axial,
      .t_max = scale * model.far / axial,
      .time = time,
  };
}

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_CAMERA_RAYS_H_
