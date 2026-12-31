// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a device finds the camera of a render product among the cameras
// it holds, and makes its camera model, which says how rays leave the camera
// (include/umbra/device/memory/frame_camera.h). When the device holds the
// camera, the model is of that camera. When it does not, there is no model, so
// the device cannot render through the wrong one.

#include "umbra/device/memory/frame_camera.h"

#include <gtest/gtest.h>

#include <optional>

#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/device/memory/id_table.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/shared/prim/camera.h"
#include "umbra/shared/prim/prim_id.h"
#include "umbra/shared/product/frame_parameters.h"
#include "umbra/shared/product/image.h"

namespace umbra::device::memory {
namespace {

// The view of a camera that the table holds as itself.
shared::prim::Camera Itself(const shared::prim::Camera& held) { return held; }

// The frame parameters of camera `camera`, for a 4 × 4 image.
shared::product::FrameParameters FrameOf(shared::prim::CameraId camera) {
  return {
      .shutter = {},
      .camera = camera,
      .image =
          {
              .resolution = {4, 4},
              .window = {.first = {0, 0}, .end = {4, 4}},
              .pixel_aspect_ratio = 1.0F,
              .aspect_ratio_conform_policy =
                  shared::product::AspectRatioConformPolicy::kExpandAperture,
          },
      .motion_blur = shared::product::MotionBlur::kEnabled,
      .depth_of_field = shared::product::DepthOfField::kEnabled,
      .samples_per_pixel = base::quantity::SampleCount(1),
      .vars = {},
  };
}

// The model comes from the frame's camera. The table holds an orthographic
// camera, whose rays all run side by side, so the model is orthographic. A
// model made from nothing would not be.
TEST(FrameCameraModelTest, MakesTheModelOfTheFramesCamera) {
  IdTable<shared::prim::Camera, shared::prim::CameraId> cameras;
  cameras.Reserve(shared::prim::IdCount<shared::prim::CameraId>(2));
  shared::prim::Camera camera;
  camera.id = shared::prim::CameraId{1};
  camera.projection = shared::prim::Projection::kOrthographic;
  camera.aperture = {base::quantity::Meters<double>(2.0),
                     base::quantity::Meters<double>(2.0)};
  ASSERT_TRUE(cameras.Add(camera.id, camera).has_value());

  const std::optional<render::backend::camera::CameraModel> model =
      FrameCameraModel(cameras, FrameOf(shared::prim::CameraId{1}), Itself);

  EXPECT_EQ(model.value_or(render::backend::camera::CameraModel{}).projection,
            shared::prim::Projection::kOrthographic);
}

// A table without the frame's camera gives no model. The table here is
// empty.
TEST(FrameCameraModelTest, MakesNoneWithoutTheFramesCamera) {
  IdTable<shared::prim::Camera, shared::prim::CameraId> cameras;
  cameras.Reserve(shared::prim::IdCount<shared::prim::CameraId>(2));

  EXPECT_FALSE(
      FrameCameraModel(cameras, FrameOf(shared::prim::CameraId{1}), Itself)
          .has_value());
}

}  // namespace
}  // namespace umbra::device::memory
