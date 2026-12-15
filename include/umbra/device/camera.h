// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A camera, as the stage's Camera prim describes it, every length in
// meters.
//
// Read in the units and conventions of render data: see
// include/umbra/device/render_data.h.

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <tuple>

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/device/prim_id.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// How a camera projects the world onto its aperture (see
// include/umbra/camera/camera_rays.h for the camera model).
enum class Projection : std::uint8_t {
  // Through a center: rays fan out from the lens, and farther things look
  // smaller.
  kPerspective,
  // Along the camera's axis: rays are parallel, and size does not change
  // with distance.
  kOrthographic,
};

// A camera, as the stage's Camera prim describes it, every length in meters
// (see include/umbra/camera/camera_rays.h for the camera model).
struct Camera {
  // Its id among the cameras.
  CameraId id{};
  // The path of its prim ("/World/cam").
  std::string_view path;
  // How it projects the world onto its aperture.
  Projection projection = Projection::kPerspective;
  // Its transform, one per motion sample. The camera looks down its -Z
  // axis, +Y up.
  std::span<const math::Transformd<math::Camera, math::World>> camera_to_world;
  // The distance from the lens to the film, for an object at infinity: with the
  // aperture, it sets the field of view of a perspective camera. Unused by an
  // orthographic one.
  core::Meters<double> focal_length{0.0};
  // The size of the film, horizontal then vertical: the window
  // a perspective camera sees through at the focal length, or the extent of
  // the world an orthographic camera sees.
  std::array<core::Meters<double>, 2> aperture{};
  // How far the film's center lies from the lens's axis, horizontal then
  // vertical: a shift of the view without a turn of the camera.
  std::array<core::Meters<double>, 2> aperture_offset{};
  // The near and far clipping distances, along the camera's -Z axis: it sees
  // only what lies between the two planes across that axis.
  std::array<core::Meters<double>, 2> clipping_range{};
  // The f-number of the lens, N = focal length over the diameter of the
  // lens's opening; 0 for a pinhole, with no depth of field.
  double f_stop = 0.0;
  // The distance from the lens to the plane in focus, along the camera's
  // -Z axis; points on that plane image to a single point. Read
  // only with depth of field.
  core::Meters<double> focus_distance{0.0};
  // The linear scale of its physical exposure at the frame, from its
  // exposure attributes: responsivity · (time · ISO / 100 · 2ᴱ) / N², with E
  // exposure in stops and N exposure:fStop; 1 with their defaults. That
  // exposure f-stop is not f_stop, so a pinhole is still exposed.
  float exposure_scale = 1.0F;
};

// The members of a camera, in order (see include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Camera& camera) {
  const auto& [id, path, projection, camera_to_world, focal_length, aperture,
               aperture_offset, clipping_range, f_stop, focus_distance,
               exposure_scale] = camera;
  return std::tie(id, path, projection, camera_to_world, focal_length, aperture,
                  aperture_offset, clipping_range, f_stop, focus_distance,
                  exposure_scale);
}

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END
