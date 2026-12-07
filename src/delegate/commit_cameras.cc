// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the cameras of a commit are indexed. Why only the cameras seen
// through are committed, and when one is placed again, is in
// src/delegate/commit_cameras.h.
//
// 1. A camera already indexed by this commit keeps its id.
// 2. A camera the ledger does not hold is taken an id, placed over the
//    shutter and added; one it holds is placed and updated when it synced
//    or the shutter changed, and left as the devices hold it otherwise.
// 3. Once every product has indexed its camera, the held cameras none
//    indexed are removed and their ids freed.

#include "commit_cameras.h"

#include <pxr/usd/sdf/path.h>

#include <expected>
#include <format>
#include <string_view>

#include "hydra.h"
#include "ledger.h"
#include "motion_samples.h"
#include "umbra/core/error.h"
#include "umbra/device/camera_rays.h"
#include "umbra/device/render_data.h"

namespace umbra::delegate::internal {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// A camera model holds every motion sample of a camera's transform: the
// device's fixed array is at least as long as the most samples the delegate
// resamples a prim to.
static_assert(device::kMaxCameraSamples >= kMaxMotionSamples);

std::expected<device::CameraId, Error> Cameras::Index(const pxr::SdfPath& path,
                                                      std::string_view owner) {
  if (path.IsEmpty()) {
    return std::unexpected(Error(ErrorCode::kInvalidArgument,
                                 std::format("{} have no camera", owner)));
  }
  if (const auto known = seen_.find(path); known != seen_.end()) {
    return known->second;
  }
  const auto synced = prims_->cameras.find(path);
  if (synced == prims_->cameras.end()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("{}: the camera {} is not a Camera", owner,
                          path.GetString())));
  }
  CameraPrim& camera = *synced->second;
  const auto [held, added] = ledger_->cameras.Hold(path);
  const device::CameraId camera_id = held.second.id;
  // Place resamples the camera's transform over this commit's shutter, so
  // it runs only when the host copy is about to be viewed.
  if (added) {
    camera.Place(prims_->shutter);
    changes_->AddCamera(camera_id, camera.camera());
  } else if (camera.IsChanged() || shutter_ == ShutterChange::kChanged) {
    camera.Place(prims_->shutter);
    changes_->UpdateCamera(camera_id, camera.camera());
  }
  motion_->Add(path, camera.motion_outcome());
  seen_.emplace(path, camera_id);
  return camera_id;
}

void Cameras::RemoveUnseen() {
  ledger_->cameras.RemoveMissing(seen_, [this](const HeldCamera& held) {
    changes_->RemoveCamera(held.id);
  });
}

}  // namespace umbra::delegate::internal
