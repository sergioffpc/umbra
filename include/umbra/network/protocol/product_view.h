// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a product's camera saw a frame, as a render node gives it with its commit
// of the frame (kCommitted, include/umbra/network/protocol/protocol.h).

#pragma once

#include "umbra/base/core/safety.h"
#include "umbra/base/math/projection.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::protocol {

// How a product's camera saw the frame. The product's file records it, so that
// a program that edits the image later finds where a point of the scene lies in
// it (include/umbra/coordinator/image/product_file.h). The coordinator node
// writes that file, but holds no scene and no camera. So a render node gives it
// the view that its sync evaluated.
struct ProductView {
  // From the scene's world space to the camera's space
  // (include/umbra/base/math/spaces.h). The file's worldToCamera.
  base::math::Transformd<base::math::World, base::math::Camera> world_to_camera;
  // From world space to a position in the image, in NDC, for row vectors
  // (CameraToNdc, include/umbra/render/backend/camera/camera_rays.h).
  base::math::Projectiond<base::math::World> world_to_ndc;
  // The pixel aspect ratio of the file, with the camera's aperture
  // conformed to the image.
  float file_pixel_aspect_ratio = 1.0F;
};

}  // namespace umbra::network::protocol

UMBRA_ASSUME_NONNULL_END
