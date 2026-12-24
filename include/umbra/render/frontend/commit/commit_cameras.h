// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The cameras that a commit gives the devices: those that the frame's images
// are seen through.
//
// A scene may hold many cameras, and a render looks through one or a few. The
// render settings name a camera, and so does each render product, which is one
// image file (include/umbra/contract/product/render_vars.h). The devices get
// those cameras, and no other camera of the scene.
//
// Placing a camera. A camera may move while its shutter is open, which blurs
// the image (include/umbra/render/frontend/delegate/motion.h). The shutter is
// the interval from the moment it opens to the moment it closes. So a camera's
// host copy holds its transform, which says where it stands and where it looks,
// at several moments spread evenly over the shutter. Those are its motion
// samples (include/umbra/render/frontend/delegate/motion_samples.h), and a
// camera that stands still has one. Working them out is called placing the
// camera. The commit places a camera again in two cases:
//
// - the camera synced, so something about it changed;
// - the shutter changed. The camera is the same, but the moments to sample are
//   others.
//
// The devices build their camera model, which says how rays leave the camera,
// from the host copy (include/umbra/render/backend/camera/camera_rays.h).
//
// Exposure. A camera's exposure scale multiplies the brightness of the image. A
// scale that is not above 0, or not finite, cannot be used, and the camera
// renders at a scale of 1. Each such camera has a warning of its own, which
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

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/render/frontend/commit/commit_warnings.h"
#include "umbra/render/frontend/commit/ledger.h"
#include "umbra/render/frontend/commit/views.h"
#include "umbra/render/frontend/delegate/hydra.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::commit {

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
  Cameras(const delegate::SyncedPrims& prims UMBRA_LIFETIMEBOUND,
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
  std::expected<contract::prim::CameraId, base::core::Error> Index(
      const pxr::SdfPath& path, std::string_view owner);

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
  [[nodiscard]] const delegate::CameraPrim& Prim(const pxr::SdfPath& path) const
      UMBRA_LIFETIMEBOUND {
    return *prims_->cameras.at(path);
  }

 private:
  // The synced prims, whose cameras are placed here. They outlive the
  // commit.
  const delegate::SyncedPrims* prims_;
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
  std::map<pxr::SdfPath, contract::prim::CameraId> seen_;
  // The warning of each camera indexed whose exposure scale is ignored.
  std::vector<std::string> exposure_faults_;
};

}  // namespace umbra::render::frontend::commit

UMBRA_ASSUME_NONNULL_END
