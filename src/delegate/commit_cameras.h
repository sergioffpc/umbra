// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The cameras a commit gives the devices. They are the cameras the render
// settings and their products see through, and no other camera of the
// stage.
//
// A camera's host copy holds its transform at each motion sample within
// the frame's shutter (src/delegate/motion_samples.h). So the commit places
// a camera again when it syncs. It also places the camera again when the
// shutter changes, even though nothing on the camera did. The devices build
// their camera model from the host copy
// (include/umbra/camera/camera_rays.h).
//
// A camera whose exposure scale is ignored has a warning of its own, which
// names it. A render has few cameras, so one line each stays readable.

#pragma once

#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <cstdint>
#include <expected>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "commit_warnings.h"
#include "hydra.h"
#include "ledger.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/render_data.h"
#include "views.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// Whether the shutter changed since the last commit. When it changed, the
// commit places every camera again.
enum class ShutterChange : std::uint8_t {
  // The same shutter as the last commit. Only the cameras that synced
  // change.
  kSame,
  // Another shutter, or the first commit.
  kChanged,
};

// The cameras the settings and their products see through. A camera is
// added at the first commit that sees through it. It is updated when it
// synced or the shutter changed. It is removed once no commit sees through
// it.
class Cameras {
 public:
  Cameras(const SyncedPrims& prims UMBRA_LIFETIMEBOUND,
          Ledger& ledger UMBRA_LIFETIMEBOUND,
          MotionTallies& motion UMBRA_LIFETIMEBOUND,
          ChangeSetBuilder& changes UMBRA_LIFETIMEBOUND, ShutterChange shutter)
      : prims_(&prims),
        ledger_(&ledger),
        motion_(&motion),
        changes_(&changes),
        shutter_(shutter) {}

  // The id of the camera at `path`. `owner` names who sees through it, for
  // the error. Fails when there is no camera, or it is not a Camera.
  std::expected<device::CameraId, core::Error> Index(const pxr::SdfPath& path,
                                                     std::string_view owner);

  // Removes the held cameras that are no longer seen through. The commit
  // calls it once the settings and every product have indexed theirs.
  void RemoveUnseen();

  // Warns of each camera indexed whose exposure scale is ignored:
  //
  //   warning: usd: camera /World/camera: exposure:fStop is 0; rendered at
  //   an exposure scale of 1
  void Report(Warnings& warnings) const;

  // The camera at `path`, which Index gave an id, with its host copy as
  // placed for this commit.
  [[nodiscard]] const CameraPrim& Prim(const pxr::SdfPath& path) const
      UMBRA_LIFETIMEBOUND {
    return *prims_->cameras.at(path);
  }

 private:
  // The synced prims, whose cameras are placed here. They outlive the
  // commit.
  const SyncedPrims* prims_;
  // The ledger, whose held cameras this updates. It outlives the commit.
  Ledger* ledger_;
  // Where each camera indexed reports what resampling did with its motion.
  MotionTallies* motion_;
  // The change set the cameras are added to, updated in and removed from.
  ChangeSetBuilder* changes_;
  // Whether every held camera must be placed again.
  ShutterChange shutter_;
  // The cameras this commit sees through, with their ids. A camera that
  // several products share is placed and committed once.
  std::map<pxr::SdfPath, device::CameraId> seen_;
  // The warning of each camera indexed whose exposure scale is ignored.
  std::vector<std::string> exposure_faults_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
