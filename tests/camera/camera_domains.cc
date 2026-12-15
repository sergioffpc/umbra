// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The domains of a camera's property tests (see camera_domains.h): a model
// assembled from its optics, its screen, its clipping range, its motion and
// its shutter, each drawn apart.

#include "camera_domains.h"

#include <fuzztest/fuzztest.h>

#include <array>
#include <cstdint>

#include "property_domains.h"
#include "umbra/camera/camera_rays.h"
#include "umbra/core/quantity.h"
#include "umbra/device/camera.h"
#include "umbra/device/image.h"
#include "umbra/film/pixel_filter.h"
#include "umbra/math/plane.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

namespace umbra::camera::testing {
namespace {

using math::testing::Uniforms;

// How the camera projects, and its lens.
struct OpticalSetup {
  // Perspective or orthographic.
  device::Projection projection = device::Projection::kPerspective;
  // 0, a pinhole, among them.
  core::Meters<float> lens_radius{0.0F};
  // The distance of the plane in focus.
  core::Meters<float> focus_distance{1.0F};
};

// The image and the window of the screen it covers.
struct Screen {
  // Pixels across and down.
  math::Vector2f<math::Raster> resolution{1.0F, 1.0F};
  // The window's bottom left.
  math::Point2f<math::Screen> screen_min;
  // The window's width and height.
  math::Vector2f<math::Screen> screen_size{1.0F, 1.0F};
};

// The clipping range.
struct Clipping {
  // The near distance.
  core::Meters<float> near{1.0F};
  // The far distance, beyond the near one.
  core::Meters<float> far{2.0F};
};

// The camera's transforms over the shutter.
struct Motion {
  // The first `samples` of them are the camera's.
  std::array<math::Transformf<math::Camera, math::World>, kMaxCameraSamples>
      camera_to_world{};
  // From 1 to 3.
  std::uint32_t samples = 1;
};

// Whether the rays take their time from their samples, and the frame's.
struct Shutter {
  // Enabled or disabled.
  device::MotionBlur motion_blur = device::MotionBlur::kEnabled;
  // A uniform.
  float frame_time = 0.0F;
};

// A length from `min` to `max` meters.
fuzztest::Domain<core::Meters<float>> Lengths(float min, float max) {
  return fuzztest::Map([](float meters) { return core::Meters<float>(meters); },
                       fuzztest::InRange(min, max));
}

// Either projection, a lens of radius 0 or up to 10 cm, and a plane in
// focus from 10 cm to 100 m.
fuzztest::Domain<OpticalSetup> OpticalSetups() {
  return fuzztest::StructOf<OpticalSetup>(
      fuzztest::ElementOf({device::Projection::kPerspective,
                           device::Projection::kOrthographic}),
      fuzztest::OneOf(fuzztest::Just(core::Meters<float>()),
                      Lengths(0.0F, 0.1F)),
      Lengths(0.1F, 100.0F));
}

// An image of 1 to 4096 pixels a side, and a screen window from a
// millimeter to 10 units a side, shifted up to 1 off the axis.
fuzztest::Domain<Screen> Screens() {
  return fuzztest::Map(
      [](std::int32_t width, std::int32_t height, float across, float down,
         float shift) {
        return Screen{
            .resolution = {static_cast<float>(width),
                           static_cast<float>(height)},
            .screen_min = {shift - (0.5F * across), shift - (0.5F * down)},
            .screen_size = {across, down},
        };
      },
      fuzztest::InRange(1, 4096), fuzztest::InRange(1, 4096),
      fuzztest::InRange(1e-3F, 10.0F), fuzztest::InRange(1e-3F, 10.0F),
      fuzztest::InRange(-1.0F, 1.0F));
}

// A near distance from a millimeter to 10 m, and a far one beyond it, up
// to 10⁵ times as far.
fuzztest::Domain<Clipping> Clippings() {
  return fuzztest::Map(
      [](core::Meters<float> near, float ratio) {
        return Clipping{.near = near, .far = near * ratio};
      },
      Lengths(1e-3F, 10.0F), fuzztest::InRange(1.001F, 1e5F));
}

// The translation by `offset`, within the world.
math::Transformd<math::World, math::World> Translation(
    const math::Vectord<math::World>& offset) {
  return math::Transformd<math::World, math::World>::Translation(
      offset.x(), offset.y(), offset.z());
}

// One to three motion samples: an invertible transform, then the same
// translated by up to a kilometer along each axis.
fuzztest::Domain<Motion> Motions() {
  return fuzztest::Map(
      [](const math::Transformd<math::Camera, math::World>& first,
         const math::Vectord<math::World>& second,
         const math::Vectord<math::World>& third, std::uint32_t samples) {
        Motion motion{.samples = samples};
        motion.camera_to_world.at(0) =
            math::Transformf<math::Camera, math::World>(first);
        motion.camera_to_world.at(1) =
            math::Transformf<math::Camera, math::World>(first *
                                                        Translation(second));
        motion.camera_to_world.at(2) =
            math::Transformf<math::Camera, math::World>(first *
                                                        Translation(third));
        return motion;
      },
      math::testing::InvertibleTransforms<math::Camera, math::World>(),
      math::testing::Vectors<math::World>(),
      math::testing::Vectors<math::World>(), fuzztest::InRange(1U, 3U));
}

// Motion blur on or off, and a frame time drawn as a uniform.
fuzztest::Domain<Shutter> Shutters() {
  return fuzztest::StructOf<Shutter>(
      fuzztest::ElementOf(
          {device::MotionBlur::kEnabled, device::MotionBlur::kDisabled}),
      Uniforms());
}

}  // namespace

fuzztest::Domain<CameraModel> CameraModels() {
  return fuzztest::Map(
      [](const OpticalSetup& optics, const Screen& screen,
         const Clipping& clipping, const Motion& motion,
         const Shutter& shutter) {
        return CameraModel{
            .projection = optics.projection,
            .camera_to_world = motion.camera_to_world,
            .samples = motion.samples,
            .resolution = screen.resolution,
            .screen_min = screen.screen_min,
            .screen_size = screen.screen_size,
            .lens_radius = optics.lens_radius,
            .focus_distance = optics.focus_distance,
            .near = clipping.near,
            .far = clipping.far,
            .motion_blur = shutter.motion_blur,
            .frame_time = shutter.frame_time,
        };
      },
      OpticalSetups(), Screens(), Clippings(), Motions(), Shutters());
}

fuzztest::Domain<CameraSamples> CameraSampleSets() {
  return fuzztest::Map(
      [](float filter_x, float filter_y, float lens_x, float lens_y,
         float time) {
        return CameraSamples{
            .filter = film::SamplePixelFilter({filter_x, filter_y}),
            .lens = {lens_x, lens_y},
            .time = time,
        };
      },
      Uniforms(), Uniforms(), Uniforms(), Uniforms(), Uniforms());
}

fuzztest::Domain<std::int32_t> PixelIndices() {
  return fuzztest::InRange(-64, 4096 + 64);
}

}  // namespace umbra::camera::testing
