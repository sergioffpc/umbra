// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a device finds the camera model of a render product among
// the cameras it holds (see include/umbra/camera/frame_camera.h): from the
// frame's camera when the table holds it, and none when it does not.

#include "umbra/camera/frame_camera.h"

#include <gtest/gtest.h>

#include <optional>

#include "umbra/camera/camera_rays.h"
#include "umbra/core/quantity.h"
#include "umbra/device/camera.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/id_table.h"
#include "umbra/device/image.h"
#include "umbra/device/prim_id.h"

namespace umbra::camera {
namespace {

// A camera held as itself.
device::Camera Itself(const device::Camera& held) { return held; }

// The frame parameters of camera `camera`, for a 4×4 image.
device::FrameParameters FrameOf(device::CameraId camera) {
  return {
      .shutter = {},
      .camera = camera,
      .image =
          {
              .resolution = {4, 4},
              .window = {.x_min = 0, .y_min = 0, .x_end = 4, .y_end = 4},
              .pixel_aspect_ratio = 1.0F,
              .aspect_ratio_conform_policy =
                  device::AspectRatioConformPolicy::kExpandAperture,
          },
      .motion_blur = device::MotionBlur::kEnabled,
      .depth_of_field = device::DepthOfField::kEnabled,
      .samples_per_pixel = 1,
      .vars = {},
  };
}

TEST(FrameCameraModelTest, MakesTheModelOfTheFramesCamera) {
  device::IdTable<device::Camera, device::CameraId> cameras;
  cameras.Reserve(2);
  device::Camera camera;
  camera.id = device::CameraId{1};
  camera.projection = device::Projection::kOrthographic;
  camera.aperture = {core::Meters<double>(2.0), core::Meters<double>(2.0)};
  ASSERT_TRUE(cameras.Add(camera.id, camera).has_value());

  const std::optional<CameraModel> model =
      FrameCameraModel(cameras, FrameOf(device::CameraId{1}), Itself);

  EXPECT_EQ(model.value_or(CameraModel{}).projection,
            device::Projection::kOrthographic);
}

TEST(FrameCameraModelTest, MakesNoneWithoutTheFramesCamera) {
  device::IdTable<device::Camera, device::CameraId> cameras;
  cameras.Reserve(2);

  EXPECT_FALSE(FrameCameraModel(cameras, FrameOf(device::CameraId{1}), Itself)
                   .has_value());
}

}  // namespace
}  // namespace umbra::camera
