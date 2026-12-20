// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A Camera prim as Hydra gives it. The prim syncs first. Once the render's
// shutter is known, the commit places it: it converts the prim into its host
// copy, in meters.
//
// UsdGeomCamera describes a physical camera. It has these parts:
//
// - a lens of focal length f;
// - a film back behind the lens: the aperture's width and height, and its
//   offset from the lens's axis;
// - a projection, perspective or orthographic;
// - clipping planes;
// - a thin lens of f-number N = f / D, focused at a distance, with D the
//   diameter of its opening.
//
// N = 0 is a pinhole, with everything in focus.
// include/umbra/render/backend/camera/camera_rays.h explains the camera model,
// its depth of field and its rays.
//
// Exposure. The exposure scale is the factor by which the radiance reaching
// the film becomes a pixel value. Radiance is the flux a ray carries per
// unit projected area and solid angle, in W/(m²·sr) (see
// include/umbra/render/frontend/delegate/light.h). Hydra computes the scale
// from the exposure attributes:
//
//   responsivity · (time · ISO / 100 · 2ᴱ) / F²
//
// with E the exposure in stops and F the exposure f-stop. The scale is 1
// with the defaults. The exposure f-stop is not the lens's, so a pinhole is
// still exposed (see include/umbra/contract/prim/camera.h). The film scales the
// light of every sample by it
// (include/umbra/render/backend/pixel/accumulation.h).
//
// A scale that is not finite and positive is ignored: the camera renders at
// a scale of 1, with a warning. An exposure f-stop of 0 gives such a scale,
// and so does a negative ISO. One bad camera thus never ends a long render.

#pragma once

#include <pxr/imaging/hd/camera.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/render/frontend/delegate/meters.h"
#include "umbra/render/frontend/delegate/motion_samples.h"
#include "umbra/render/frontend/delegate/sync_counter.h"
#include "umbra/render/frontend/scene/host_copy.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

// A Camera prim, synced, with the samples of its transform over its own
// shutter. Cameras sync before the render's shutter is known. Once it is,
// the commit places the camera. Placing converts the camera into its host
// copy, in meters, with its transform resampled over that shutter.
class CameraPrim final : public pxr::HdCamera {
 public:
  // Counts its sync into `counter`, unless it is a fallback prim. Its
  // lengths are scaled by `meters_per_unit`.
  CameraPrim(const pxr::SdfPath& prim_id, SyncCounter* UMBRA_NULLABLE counter,
             MetersPerUnit meters_per_unit);

  // Syncs as HdCamera does, then samples its transform over its own shutter,
  // shutter:open to shutter:close. The render may use another shutter.
  void Sync(pxr::HdSceneDelegate* scene_delegate,
            pxr::HdRenderParam* UMBRA_NULLABLE render_param,
            pxr::HdDirtyBits* dirty_bits) override;

  // The camera's own shutter, shutter:open to shutter:close. USD authors
  // both in frames relative to the frame, and Hydra gives them as raw
  // numbers. They become frame offsets here.
  [[nodiscard]] scene::Shutter OwnShutter() const;

  // Converts the camera into its host copy, with its transform resampled
  // over `shutter`.
  void Place(const scene::Shutter& shutter);

  // The camera in meters, with its transform resampled over `shutter`,
  // without placing it. It serves a view that needs the camera before the
  // commit, such as the dicing of limit surfaces.
  [[nodiscard]] scene::Camera Sampled(const scene::Shutter& shutter) const;

  // The camera at the frame, in meters, with its one transform at the
  // frame. It has no motion.
  [[nodiscard]] scene::Camera AtFrame() const;

  // Its host copy, once placed: see camera_.
  [[nodiscard]] const scene::Camera& camera() const UMBRA_LIFETIMEBOUND {
    return camera_;
  }
  // What resampling did with its motion, once placed.
  [[nodiscard]] MotionOutcome motion_outcome() const { return motion_outcome_; }
  // Why its exposure scale is ignored, such as "exposure:fStop is 0". It is
  // empty when the scale is finite and positive, and the camera renders at
  // that scale.
  [[nodiscard]] std::optional<std::string> ExposureFault() const;
  // Whether it synced since its host copy was last committed.
  [[nodiscard]] bool IsChanged() const { return changed_ == Changed::kYes; }
  // Frees its host copy, once committed.
  void FreeHostCopy();

 private:
  // Whether it synced since its host copy was last committed. The commit
  // takes only the cameras that did.
  enum class Changed : std::uint8_t { kNo, kYes };

  // Its transform at the frame, as Hydra gives it. It maps camera space to
  // the world, in the stage's units.
  [[nodiscard]] base::math::Transformd<base::math::Camera, base::math::World>
  CameraToWorld() const;
  // The camera in meters, with `camera_to_world` as the motion samples of
  // its transform. `camera_to_world` is in the stage's units.
  [[nodiscard]] scene::Camera Converted(
      std::span<
          const base::math::Transformd<base::math::Camera, base::math::World>>
          camera_to_world) const;

  // Where it counts its syncs. Null for a fallback prim.
  SyncCounter* UMBRA_NULLABLE counter_;
  // The stage's meters per unit, by which its lengths become meters.
  MetersPerUnit meters_per_unit_;
  // See Changed.
  Changed changed_ = Changed::kNo;
  // Its exposure:fStop, which names the fault of an infinite exposure scale.
  // HdCamera reads it, but does not give it.
  // NOLINTNEXTLINE(umbra-unit-field): an f-number has no unit.
  float exposure_f_stop_ = 1.0F;
  // The samples of its transform over its own shutter, in the stage's units.
  // It holds the transform at the frame alone when that shutter spans no
  // interval.
  TimedSamples<base::math::Transformd<base::math::Camera, base::math::World>>
      transform_samples_;
  // See motion_outcome().
  MotionOutcome motion_outcome_ = MotionOutcome::kSampled;
  // Its host copy, with lengths in meters. Its transform's motion samples
  // are equally spaced over the render's shutter. It is emptied once
  // committed.
  scene::Camera camera_;
};

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
