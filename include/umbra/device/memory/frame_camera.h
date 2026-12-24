// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Finds the camera that a render product is seen through, and makes its camera
// model. A render product is an image file that a frame writes. The camera
// model is what a device needs to send rays into the scene: where the camera
// is, what part of the scene it sees and how wide its lens opens
// (include/umbra/render/backend/camera/camera_rays.h).
//
// The render frontend names the camera by its id, in the frame parameters
// (include/umbra/contract/product/frame_parameters.h). A device holds every
// camera of the scene in a table by id
// (include/umbra/device/memory/id_table.h). So it looks the camera up, and
// include/umbra/render/backend/camera/camera_model.h makes the model.
//
// The model depends on the product's image as well as on the camera. So a
// device makes it once per product, before it renders the product, and no ray
// has to do that work again. This file is host code: it runs on the CPU, for a
// GPU device too. No single-source file, which a GPU also runs, includes it
// (include/umbra/base/core/single_source.h).

#pragma once

#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/memory/id_table.h"
#include "umbra/render/backend/camera/camera_model.h"
#include "umbra/render/backend/camera/camera_rays.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::memory {

// Makes the camera model of the render product that `frame` describes, from the
// camera that `cameras` holds under the frame's camera id. Each kind of device
// keeps its cameras in a type of its own, T. `view_of` gives the
// contract::prim::Camera of a T. The result is empty when `cameras` does not
// hold the camera.
template <typename T, typename ViewOf>
[[nodiscard]] std::optional<render::backend::camera::CameraModel>
FrameCameraModel(const IdTable<T, contract::prim::CameraId>& cameras,
                 const contract::product::FrameParameters& frame,
                 const ViewOf& view_of) {
  const T* UMBRA_NULLABLE const held = cameras.Find(frame.camera);
  if (held == nullptr) {
    return std::nullopt;
  }
  return render::backend::camera::MakeCameraModel(view_of(*held), frame);
}

}  // namespace umbra::device::memory

UMBRA_ASSUME_NONNULL_END
