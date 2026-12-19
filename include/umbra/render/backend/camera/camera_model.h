// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the host makes the camera model of a render product. The model comes
// from a camera and the frame parameters. The host makes the model once per
// product, before a device renders the product.
// include/umbra/render/backend/camera/camera_rays.h explains the camera model.
//
// This file stands apart from camera_rays.h, which is single-source. This
// file reads the frame parameters
// (include/umbra/contract/product/frame_parameters.h), which are host code
// only.

#pragma once

#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/camera.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/render/backend/camera/camera_rays.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::camera {

// The camera model of `camera` for the product that `frame` renders. The
// model's aperture is conformed to the image. The model's lens is a pinhole
// without depth of field, for an orthographic camera, or with an f-number
// or a focus distance of 0. The model keeps the first kMaxCameraSamples
// motion samples. The host calls this once per product.
[[nodiscard]] CameraModel MakeCameraModel(
    const contract::prim::Camera& camera,
    const contract::product::FrameParameters& frame);

}  // namespace umbra::render::backend::camera

UMBRA_ASSUME_NONNULL_END
