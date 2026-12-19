// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The camera model of a render product, from the cameras a device holds by
// id. A device makes the model once per product, before it renders the
// product. include/umbra/render/backend/camera/camera_model.h makes the model
// of one camera. include/umbra/render/backend/camera/camera_rays.h explains the
// camera model.
//
// This file is host code for the devices. It reads a device's id table
// (include/umbra/device/memory/id_table.h) and the frame parameters
// (include/umbra/contract/product/frame_parameters.h). It is the one file of
// the module that reads an id table. No single-source file includes it.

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

// The camera model of the render product that `frame` describes. The
// function finds the frame's camera in `cameras`. `view_of` gives the
// contract::prim::Camera of a value that `cameras` holds. The result is empty
// when `cameras` holds no such camera. A device makes the model once per
// product, before it renders.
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
