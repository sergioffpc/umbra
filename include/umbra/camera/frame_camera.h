// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The camera model of a render product. The host makes the model once per
// product, before a device renders the product. The model comes from a
// camera and the frame parameters, or from the cameras a device holds by
// id. include/umbra/camera/camera_rays.h explains the camera model.
//
// This file stands apart from camera_rays.h, which is single-source. This
// file reads the frame parameters (include/umbra/device/frame_parameters.h)
// and a device's id table (include/umbra/device/id_table.h). Both are host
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

// The camera model of `camera` for the product that `frame` renders. The
// model's aperture is conformed to the image. The model's lens is a pinhole
// without depth of field, for an orthographic camera, or with an f-number
// or a focus distance of 0. The model keeps the first kMaxCameraSamples
// motion samples. The host calls this once per product.
[[nodiscard]] CameraModel MakeCameraModel(const device::Camera& camera,
                                          const device::FrameParameters& frame);

// The camera model of the render product that `frame` describes. The
// function finds the frame's camera in `cameras`. `view_of` gives the
// device::Camera of a value that `cameras` holds. The result is empty when
// `cameras` holds no such camera. A device makes the model once per
// product, before it renders.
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
