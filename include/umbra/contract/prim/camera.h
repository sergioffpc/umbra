// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A camera, as a device receives it. The scene describes a camera as a
// photographer does: by its film, its focal length, and how wide its lens
// opens. include/umbra/render/backend/camera/camera_model.h explains these, and
// turns them into what the rays need.
// include/umbra/render/backend/camera/camera_rays.h makes the rays, and
// explains the projections, the lens and depth of field.
//
// The lengths are in meters, also those that photographers give in millimeters:
// a 50 mm lens has a focal length of 0.05. See
// include/umbra/contract/prim/render_data.h for the conventions.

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

// How a camera turns the world into a flat image
// (include/umbra/render/backend/camera/camera_rays.h).
enum class Projection : std::uint8_t {
  // The rays spread out from the lens, so farther things look smaller.
  kPerspective,
  // The rays run side by side, so a thing has one size at any distance.
  kOrthographic,
};

// A camera: where it stands, its film and its lens.
struct Camera {
  // Its id among the cameras.
  CameraId id{};
  // The path of its prim ("/World/cam").
  std::string_view path;
  // How it turns the world into a flat image.
  Projection projection = Projection::kPerspective;
  // Its transform, one per motion sample. In its own space, the camera looks
  // along -Z, with +Y up.
  std::span<const base::math::Transformd<base::math::Camera, base::math::World>>
      camera_to_world;
  // The distance from the lens to the film, for a lens focused infinitely far
  // away. The longer it is, the less of the scene a perspective camera sees. An
  // orthographic camera does not use it.
  base::quantity::Meters<double> focal_length{0.0};
  // The size of the film, horizontal then vertical. USD calls it the aperture.
  // It is not the opening of the lens. An orthographic camera sees a piece of
  // the world of exactly this size.
  std::array<base::quantity::Meters<double>, 2> aperture{};
  // How far the film's center lies from the lens's axis, horizontal then
  // vertical. It shifts the view without turning the camera.
  std::array<base::quantity::Meters<double>, 2> aperture_offset{};
  // The nearest and the farthest distance that the camera sees, along its -Z
  // axis. What is nearer than the first or farther than the second is cut away.
  std::array<base::quantity::Meters<double>, 2> clipping_range{};
  // The f-number of the lens: the focal length divided by the width of the
  // opening. A 50 mm lens at 2 opens 25 mm wide. 0 stands for a pinhole, which
  // blurs nothing.
  double f_stop = 0.0;
  // The distance from the lens to the plane in focus, along the camera's -Z
  // axis. What lies on that plane is sharp. Without it, at 0, everything is.
  base::quantity::Meters<double> focus_distance{0.0};
  // How bright the image comes out: the factor that multiplies the light of
  // every sample. Hydra computes it from the exposure attributes of the camera,
  // such as the exposure time and the ISO
  // (include/umbra/render/frontend/delegate/camera_prim.h). With their defaults
  // it is 1. One of them is an f-number of its own, exposure:fStop. It is not
  // f_stop, so a pinhole has an exposure too.
  // NOLINTNEXTLINE(custom-umbra-unit-field): a linear scale has no unit.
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
