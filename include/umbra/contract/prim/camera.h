// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A camera, as the stage's Camera prim describes it. Every length is in
// meters.
//
// Read in the units and conventions of render data: see
// include/umbra/contract/prim/render_data.h.

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <tuple>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/prim/prim_id.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::prim {

// How a camera projects the world onto its aperture. See
// include/umbra/render/backend/camera/camera_rays.h for the camera model.
enum class Projection : std::uint8_t {
  // Through a center. Rays fan out from the lens, and farther things look
  // smaller.
  kPerspective,
  // Along the camera's axis. Rays are parallel, and size does not change
  // with distance.
  kOrthographic,
};

// A camera, as the stage's Camera prim describes it. Every length is in
// meters. See include/umbra/render/backend/camera/camera_rays.h for the camera
// model.
struct Camera {
  // Its id among the cameras.
  CameraId id{};
  // The path of its prim ("/World/cam").
  std::string_view path;
  // How it projects the world onto its aperture.
  Projection projection = Projection::kPerspective;
  // Its transform, one per motion sample. The camera looks down its -Z
  // axis, with +Y up.
  std::span<const base::math::Transformd<base::math::Camera, base::math::World>>
      camera_to_world;
  // The distance from the lens to the film, for an object at infinity. With
  // the aperture, it sets the field of view of a perspective camera. An
  // orthographic camera does not read it.
  base::quantity::Meters<double> focal_length{0.0};
  // The size of the film, horizontal then vertical. A perspective camera sees
  // through this window at the focal length. An orthographic camera sees this
  // extent of the world.
  std::array<base::quantity::Meters<double>, 2> aperture{};
  // How far the film's center lies from the lens's axis, horizontal then
  // vertical. It shifts the view without turning the camera.
  std::array<base::quantity::Meters<double>, 2> aperture_offset{};
  // The near and far clipping distances, along the camera's -Z axis. The
  // camera sees only what lies between the two planes across that axis.
  std::array<base::quantity::Meters<double>, 2> clipping_range{};
  // The f-number of the lens: N = focal length / diameter of the lens's
  // opening. 0 is a pinhole, with no depth of field.
  double f_stop = 0.0;
  // The distance from the lens to the plane in focus, along the camera's
  // -Z axis. Points on that plane image to a single point. Only depth of
  // field reads it.
  base::quantity::Meters<double> focus_distance{0.0};
  // The linear scale of the camera's physical exposure at the frame. It comes
  // from the exposure attributes:
  //
  //   scale = responsivity · (time · ISO / 100 · 2ᴱ) / N²
  //
  // E is the exposure in stops, and N is exposure:fStop. The defaults give 1.
  // That exposure f-stop is not f_stop, so a pinhole is still exposed. Hydra
  // computes the scale from the stops. So the camera holds no stops, and the
  // scale is a number without unit.
  // NOLINTNEXTLINE(umbra-unit-field): a linear scale has no unit.
  float exposure_scale = 1.0F;
};

// The members of a camera, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const Camera& camera) {
  const auto& [id, path, projection, camera_to_world, focal_length, aperture,
               aperture_offset, clipping_range, f_stop, focus_distance,
               exposure_scale] = camera;
  return std::tie(id, path, projection, camera_to_world, focal_length, aperture,
                  aperture_offset, clipping_range, f_stop, focus_distance,
                  exposure_scale);
}

}  // namespace umbra::contract::prim

UMBRA_ASSUME_NONNULL_END
