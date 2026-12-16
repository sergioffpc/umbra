// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A Camera prim, as Hydra gives it, synced, then placed once the shutter
// the render uses is known: converted into its host copy, in meters.
//
// UsdGeomCamera describes a physical camera: a lens of focal length f in
// front of a film back (the aperture, its width and height, offset from
// the lens's axis), perspective or orthographic, clipping planes, and a
// thin lens of f-number N = f / D, with D the diameter of its opening,
// focused at a distance; N = 0 is a pinhole, with everything in focus. The
// camera model, its depth of field and its rays are explained in
// include/umbra/camera/camera_rays.h. Its exposure is the linear scale
// Hydra computes from the exposure attributes, responsivity ·
// (time · ISO / 100 · 2ᴱ) / F², E the exposure in stops and F its f-stop, 1
// with their defaults: the factor by which the radiance reaching the film (the
// flux a ray carries per unit projected area and solid angle, in W/(m²·sr); see
// src/delegate/light.h) becomes a pixel value. Its exposure f-stop is not the
// lens's, so a pinhole is still exposed (see
// include/umbra/device/camera.h); the scale is carried to the devices,
// which do not apply it: a pixel holds the light in nits, unexposed.

#pragma once

#include <pxr/imaging/hd/camera.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <cstdint>
#include <span>

#include "host_copy.h"
#include "motion_samples.h"
#include "sync_counter.h"
#include "umbra/core/safety.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// A Camera prim, synced, with the samples of its transform over its own
// shutter: the cameras sync before the shutter the render uses is known.
// Once it is, the commit places the camera: converts it into its host copy,
// in meters, its transform resampled over that shutter.
class CameraPrim final : public pxr::HdCamera {
 public:
  // Counts its sync into `counter`, unless it is a fallback prim; its lengths
  // are scaled by `meters_per_unit`.
  CameraPrim(const pxr::SdfPath& prim_id, SyncCounter* UMBRA_NULLABLE counter,
             double meters_per_unit);

  // Syncs as HdCamera does, then samples its transform over its own shutter
  // (shutter:open to shutter:close), which it may not render with.
  void Sync(pxr::HdSceneDelegate* scene_delegate,
            pxr::HdRenderParam* UMBRA_NULLABLE render_param,
            pxr::HdDirtyBits* dirty_bits) override;

  // Converts it into its host copy, its transform resampled over `shutter`.
  void Place(const host::Shutter& shutter);

  // It, in meters, its transform resampled over `shutter`, without placing
  // it: for a view that needs the camera before the commit (the dicing of
  // subdivision surfaces).
  [[nodiscard]] host::Camera Sampled(const host::Shutter& shutter) const;

  // It at the frame, in meters, with the one transform it has at the frame:
  // no motion.
  [[nodiscard]] host::Camera AtFrame() const;

  // Its host copy, once placed: see camera_.
  [[nodiscard]] const host::Camera& camera() const UMBRA_LIFETIMEBOUND {
    return camera_;
  }
  // What resampling did with its motion, once placed.
  [[nodiscard]] MotionOutcome motion_outcome() const { return motion_outcome_; }
  // Whether it synced since its host copy was last committed.
  [[nodiscard]] bool IsChanged() const { return changed_ == Changed::kYes; }
  // Frees its host copy, once committed.
  void FreeHostCopy();

 private:
  // Whether it synced since its host copy was last committed: the commit
  // takes only the cameras that did.
  enum class Changed : std::uint8_t { kNo, kYes };

  // Its transform at the frame, as Hydra gives it: from the camera's space
  // to the world, in the stage's units.
  [[nodiscard]] math::Transformd<math::Camera, math::World> CameraToWorld()
      const;
  // It, in meters, with the motion samples of its transform
  // `camera_to_world`, in the stage's units.
  [[nodiscard]] host::Camera Converted(
      std::span<const math::Transformd<math::Camera, math::World>>
          camera_to_world) const;

  // Where it counts its syncs; null for a fallback prim.
  SyncCounter* UMBRA_NULLABLE counter_;
  // The stage's meters per unit, by which its lengths become meters.
  double meters_per_unit_;
  // See Changed.
  Changed changed_ = Changed::kNo;
  // The samples of its transform over its own shutter, in the stage's units:
  // its transform at the frame alone when that shutter spans no interval.
  TimedSamples<math::Transformd<math::Camera, math::World>> transform_samples_;
  // See motion_outcome().
  MotionOutcome motion_outcome_ = MotionOutcome::kSampled;
  // Its host copy: lengths in meters, its transform's motion samples
  // equally spaced over the render's shutter; emptied once committed.
  host::Camera camera_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
