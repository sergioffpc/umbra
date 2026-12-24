// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The domains of a camera's property tests (see camera_domains.h). A model
// is assembled from five parts, each drawn apart: its optics, its screen,
// its clipping range, its motion and its shutter.

#include "camera_domains.h"

#include <fuzztest/fuzztest.h>

#include <array>
#include <cstdint>

#include "property_domains.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/contract/prim/camera.h"
#include "umbra/contract/product/image.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/backend/pixel/pixel_filter.h"

namespace umbra::render::backend::camera::testing {
namespace {

using base::math::testing::Uniforms;

// How the camera projects, and the camera's lens.
struct OpticalSetup {
  // Perspective or orthographic.
  contract::prim::Projection projection =
      contract::prim::Projection::kPerspective;
  // The lens's radius. 0, a pinhole, is among the values drawn.
  base::quantity::Meters<float> lens_radius{0.0F};
  // The distance from the lens to the plane in focus.
  base::quantity::Meters<float> focus_distance{1.0F};
};

// The image, and the screen window that the camera sees it through.
struct Screen {
  // The image's pixels across and down.
  base::math::Vector2f<base::math::Raster> resolution{1.0F, 1.0F};
  // The window's bottom left.
  base::math::Point2f<base::math::Screen> screen_min;
  // The window's width and height.
  base::math::Vector2f<base::math::Screen> screen_size{1.0F, 1.0F};
};

// The clipping range.
struct Clipping {
  // The near clipping distance.
  base::quantity::Meters<float> near{1.0F};
  // The far clipping distance, beyond the near one.
  base::quantity::Meters<float> far{2.0F};
};

// The camera's motion samples over the shutter.
struct Motion {
  // The camera-to-world transforms. The first `samples` of them are the
  // camera's.
  std::array<base::math::Transformf<base::math::Camera, base::math::World>,
             kMaxCameraSamples>
      camera_to_world{};
  // How many motion samples the camera has, from 1 to 3.
  std::uint32_t samples = 1;
};

// Whether the rays take their time from their samples, and the frame's
// time.
struct Shutter {
  // Whether motion blur is enabled or disabled.
  contract::product::MotionBlur motion_blur =
      contract::product::MotionBlur::kEnabled;
  // How far through the shutter the frame lies, in [0, 1).
  float uniform = 0.0F;
};

// A length from `min` to `max` meters.
fuzztest::Domain<base::quantity::Meters<float>> Lengths(float min, float max) {
  return fuzztest::Map(
      [](float meters) { return base::quantity::Meters<float>(meters); },
      fuzztest::InRange(min, max));
}

// Either projection, a lens of radius 0 or up to 10 cm, and a plane in
// focus from 10 cm to 100 m away.
fuzztest::Domain<OpticalSetup> OpticalSetups() {
  return fuzztest::StructOf<OpticalSetup>(
      fuzztest::ElementOf({contract::prim::Projection::kPerspective,
                           contract::prim::Projection::kOrthographic}),
      fuzztest::OneOf(fuzztest::Just(base::quantity::Meters<float>()),
                      Lengths(0.0F, 0.1F)),
      Lengths(0.1F, 100.0F));
}

// An image of 1 to 4096 pixels a side. Its screen window measures from
// 0.001 to 10 units a side, and is shifted up to 1 unit off the axis.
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

// A near distance from 1 mm to 10 m, and a far distance beyond it, up to
// 10⁵ times as far.
fuzztest::Domain<Clipping> Clippings() {
  return fuzztest::Map(
      [](base::quantity::Meters<float> near, float ratio) {
        return Clipping{.near = near, .far = near * ratio};
      },
      Lengths(1e-3F, 10.0F), fuzztest::InRange(1.001F, 1e5F));
}

// The translation by `offset`, within the world.
base::math::Transformd<base::math::World, base::math::World> Translation(
    const base::math::Vectord<base::math::World>& offset) {
  return base::math::Transformd<base::math::World,
                                base::math::World>::Translation(offset.x(),
                                                                offset.y(),
                                                                offset.z());
}

// One to three motion samples. The first is a transform that has an inverse.
// The others are the first, moved by up to a kilometer along each axis.
fuzztest::Domain<Motion> Motions() {
  return fuzztest::Map(
      [](const base::math::Transformd<base::math::Camera, base::math::World>&
             first,
         const base::math::Vectord<base::math::World>& second,
         const base::math::Vectord<base::math::World>& third,
         std::uint32_t samples) {
        Motion motion{.samples = samples};
        motion.camera_to_world.at(0) =
            base::math::Transformf<base::math::Camera, base::math::World>(
                first);
        motion.camera_to_world.at(1) =
            base::math::Transformf<base::math::Camera, base::math::World>(
                first * Translation(second));
        motion.camera_to_world.at(2) =
            base::math::Transformf<base::math::Camera, base::math::World>(
                first * Translation(third));
        return motion;
      },
      base::math::testing::InvertibleTransforms<base::math::Camera,
                                                base::math::World>(),
      base::math::testing::Vectors<base::math::World>(),
      base::math::testing::Vectors<base::math::World>(),
      fuzztest::InRange(1U, 3U));
}

// Motion blur enabled or disabled, and a frame time drawn as a uniform.
fuzztest::Domain<Shutter> Shutters() {
  return fuzztest::StructOf<Shutter>(
      fuzztest::ElementOf({contract::product::MotionBlur::kEnabled,
                           contract::product::MotionBlur::kDisabled}),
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
            .samples = base::quantity::MotionSampleCount(motion.samples),
            .resolution = screen.resolution,
            .screen_min = screen.screen_min,
            .screen_size = screen.screen_size,
            .lens_radius = optics.lens_radius,
            .focus_distance = optics.focus_distance,
            .near = clipping.near,
            .far = clipping.far,
            .motion_blur = shutter.motion_blur,
            .frame_time = base::quantity::ShutterFraction(shutter.uniform),
        };
      },
      OpticalSetups(), Screens(), Clippings(), Motions(), Shutters());
}

fuzztest::Domain<CameraSamples> CameraSampleSets() {
  return fuzztest::Map(
      [](float filter_x, float filter_y, float lens_x, float lens_y,
         float time) {
        return CameraSamples{
            .filter = pixel::SamplePixelFilter({filter_x, filter_y}),
            .lens = {lens_x, lens_y},
            .time = base::quantity::ShutterFraction(time),
        };
      },
      Uniforms(), Uniforms(), Uniforms(), Uniforms(), Uniforms());
}

fuzztest::Domain<std::int32_t> PixelIndices() {
  return fuzztest::InRange(-64, 4096 + 64);
}

}  // namespace umbra::render::backend::camera::testing
