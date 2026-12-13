// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The camera model of a render product, which the host makes once per
// product, before a device renders it: from a camera and the frame
// parameters, and from the cameras a device holds by id. It is apart from
// include/umbra/camera/camera_rays.h, which is single-source, because it
// reads the frame parameters (include/umbra/device/frame_parameters.h) and
// a device's id table (include/umbra/device/id_table.h), which are host
// code only.

#pragma once

#include <optional>

#include "umbra/camera/camera_rays.h"
#include "umbra/core/safety.h"
#include "umbra/device/camera.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/id_table.h"
#include "umbra/device/prim_id.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::camera {

// The camera model of `camera` for the product `frame` renders: its aperture
// conformed to the image, and its lens a pinhole without depth of field,
// for an orthographic camera, or with an f-number or a focus distance of
// 0. It keeps the first kMaxCameraSamples motion samples. Host code, once
// per product.
[[nodiscard]] CameraModel MakeCameraModel(const device::Camera& camera,
                                          const device::FrameParameters& frame);

// The camera model of the render product `frame` describes, from its
// camera in `cameras`, whose camera `view_of` gives of the value held:
// none when it holds no such camera. A device makes it once per product,
// before it renders; the camera model is explained in
// include/umbra/camera/camera_rays.h.
template <typename T, typename ViewOf>
[[nodiscard]] std::optional<CameraModel> FrameCameraModel(
    const device::IdTable<T, device::CameraId>& cameras,
    const device::FrameParameters& frame, const ViewOf& view_of) {
  const T* UMBRA_NULLABLE const held = cameras.Find(frame.camera);
  if (held == nullptr) {
    return std::nullopt;
  }
  return MakeCameraModel(view_of(*held), frame);
}

}  // namespace umbra::camera

UMBRA_ASSUME_NONNULL_END
