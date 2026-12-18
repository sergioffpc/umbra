// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the host makes the camera model of a render product. The model comes
// from a camera and the frame parameters. The host makes the model once per
// product, before a device renders the product.
// include/umbra/camera/camera_rays.h explains the camera model.
//
// This file stands apart from camera_rays.h, which is single-source. This
// file reads the frame parameters (include/umbra/device/frame_parameters.h),
// which are host code only.

#pragma once

#include "umbra/camera/camera_rays.h"
#include "umbra/core/safety.h"
#include "umbra/device/camera.h"
#include "umbra/device/frame_parameters.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::camera {

// The camera model of `camera` for the product that `frame` renders. The
// model's aperture is conformed to the image. The model's lens is a pinhole
// without depth of field, for an orthographic camera, or with an f-number
// or a focus distance of 0. The model keeps the first kMaxCameraSamples
// motion samples. The host calls this once per product.
[[nodiscard]] CameraModel MakeCameraModel(const device::Camera& camera,
                                          const device::FrameParameters& frame);

}  // namespace umbra::camera

UMBRA_ASSUME_NONNULL_END
