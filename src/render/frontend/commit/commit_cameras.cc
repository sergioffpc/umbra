// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a commit indexes its cameras, which means giving each one an id.
// include/umbra/render/frontend/commit/commit_cameras.h says why only the
// cameras seen through are committed, and when one is placed again.
//
// 1. A camera that this commit already indexed keeps its id. Several products
//    may share one camera.
// 2. A camera the ledger does not hold takes an id. The commit places it over
//    the shutter and adds it.
// 3. A camera the ledger holds is placed and updated when it synced or the
//    shutter changed. Otherwise it stays as the devices hold it.
// 4. Once every product has indexed its camera, the commit removes the held
//    cameras that none indexed, and frees their ids.
// 5. The commit warns of the cameras indexed whose exposure scale is ignored.
//    Each warning is logged once a render.

#include "umbra/render/frontend/commit/commit_cameras.h"

#include <pxr/usd/sdf/path.h>

#include <expected>
#include <format>
#include <string>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/frontend/commit/commit_warnings.h"
#include "umbra/render/frontend/commit/ledger.h"
#include "umbra/render/frontend/delegate/hydra.h"
#include "umbra/render/frontend/delegate/motion_samples.h"

namespace umbra::render::frontend::commit {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// A camera model holds every motion sample of a camera's transform. The
// device's fixed array is at least as long as the most samples the render
// delegate resamples a prim to.
static_assert(backend::camera::kMaxCameraSamples >=
              delegate::kMaxMotionSamples.Value());

std::expected<contract::prim::CameraId, Error> Cameras::Index(
    const pxr::SdfPath& path, std::string_view owner) {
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
  delegate::CameraPrim& camera = *synced->second;
  const auto [held, added] = ledger_->cameras.Hold(path);
  const contract::prim::CameraId camera_id = held.second.id;
  // Place resamples the camera's transform over this commit's shutter. So
  // it runs only when the change set is about to view the host copy.
  if (added) {
    camera.Place(prims_->shutter);
    changes_->AddCamera(camera_id, camera.camera());
  } else if (camera.IsChanged() || shutter_ == ShutterChange::kChanged) {
    camera.Place(prims_->shutter);
    changes_->UpdateCamera(camera_id, camera.camera());
  }
  motion_->Add(path, camera.motion_outcome());
  if (const auto fault = camera.ExposureFault(); fault.has_value()) {
    exposure_faults_.push_back(
        std::format("camera {}: {}; rendered at an exposure scale of 1",
                    path.GetString(), *fault));
  }
  seen_.emplace(path, camera_id);
  return camera_id;
}

void Cameras::RemoveUnseen() {
  ledger_->cameras.RemoveMissing(seen_, [this](const HeldCamera& held) {
    changes_->RemoveCamera(held.id);
  });
}

void Cameras::Report(Warnings& warnings) const {
  for (const std::string& fault : exposure_faults_) {
    warnings.Warn(fault);
  }
}

}  // namespace umbra::render::frontend::commit
