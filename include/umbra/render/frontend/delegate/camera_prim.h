// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A camera, as Hydra gives it, and its conversion into a host copy.
//
// What a camera is. USD describes one as a real camera. It has a lens of some
// focal length, a rectangle of film behind it (the aperture, which may lie off
// the center), and the distance that it is focused at. The f-number says how
// far the lens is open: it is the focal length divided by the width of the
// opening. A small one blurs what is out of focus. 0 stands for a pinhole, with
// everything sharp. A camera also has a projection, perspective or
// orthographic, and two clipping planes, which cut away what is too near or too
// far. include/umbra/render/backend/camera/camera_rays.h explains all of this,
// and makes rays of it.
//
// Exposure. How bright does a photograph come out? The light on the film is the
// same for all the settings below, but the film may gather it for longer, or be
// more sensitive. The exposure scale is the one factor that a camera's settings
// come to. The film multiplies the light of every sample by it
// (include/umbra/render/backend/pixel/accumulation.h). Hydra computes it from
// the exposure attributes:
//
//   responsivity · (time · ISO / 100 · 2^exposure) / f-stop²
//
// - time is how long the film gathers light, in seconds;
// - ISO is how sensitive the film is, with 100 as the reference;
// - exposure is a number of stops, each of which doubles the light;
// - f-stop is how far the lens is open. A lens twice as narrow lets in a
//   quarter of the light, so it is squared;
// - responsivity is how strongly the sensor as a whole responds.
//
// With the defaults, the scale is 1. For a time of 1/50 s, an ISO of 400 and an
// f-stop of 2, it is (1/50 · 4) / 4 = 0.02.
//
// This f-stop is an attribute of its own, and not the f-number that blurs. So a
// pinhole camera has an exposure too (include/umbra/contract/prim/camera.h).
//
// A setting may make the scale useless: an f-stop of 0 makes it infinite, and a
// negative ISO makes it negative. Such a scale is ignored. The camera renders
// at a scale of 1, with a warning, so that one bad camera does not end a long
// render.
//
// When it is converted. A camera syncs before the render's shutter is known,
// since the shutter is itself a setting of the camera. So the sync keeps the
// transform at the times that Hydra gives. Once the shutter is chosen, the
// commit places the camera: it converts it into the host copy, in meters, with
// the transform sampled over that shutter.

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
  // NOLINTNEXTLINE(custom-umbra-unit-field): an f-number has no unit.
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
