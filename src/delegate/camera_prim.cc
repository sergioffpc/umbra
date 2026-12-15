// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The sync and the placement of a Camera prim. The physical camera it
// describes is summarized in src/delegate/camera_prim.h and explained in
// include/umbra/camera/camera_rays.h.
//
// How a camera syncs and is placed:
//   1. Sync lets HdCamera read its attributes (focal length and apertures
//      already in the stage's units, f-stop, focus distance, clipping range,
//      exposure scale), then samples its transform over its own shutter.
//   2. Place, once the render's shutter is known, resamples those samples
//      to equally spaced times over it (see src/delegate/motion_samples.h).
//   3. Converted scales every length, the translations of the transforms
//      among them, into meters; the f-number and the exposure scale have
//      no unit and are kept.

#include "camera_prim.h"

#include <pxr/base/gf/range1f.h>
#include <pxr/imaging/hd/camera.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/usd/sdf/path.h>

#include <array>
#include <span>

#include "gf.h"
#include "host_copy.h"
#include "meters.h"
#include "motion.h"
#include "sync_counter.h"
#include "umbra/core/safety.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/render/frame_statistics.h"

namespace umbra::delegate::internal {

CameraPrim::CameraPrim(const pxr::SdfPath& prim_id,
                       SyncCounter* UMBRA_NULLABLE counter,
                       double meters_per_unit)
    : pxr::HdCamera(prim_id),
      counter_(counter),
      meters_per_unit_(meters_per_unit) {}

void CameraPrim::Sync(pxr::HdSceneDelegate* scene_delegate,
                      pxr::HdRenderParam* UMBRA_NULLABLE render_param,
                      pxr::HdDirtyBits* dirty_bits) {
  const SyncTimer timer(counter_, render::PrimType::kCamera);
  pxr::HdCamera::Sync(scene_delegate, render_param, dirty_bits);
  const host::Shutter shutter{
      .open = GetShutterOpen(),
      .close = GetShutterClose(),
  };
  // A fallback camera, which has no path, has no samples to give.
  transform_samples_ =
      SampleTransform(*scene_delegate, GetId(), CameraToWorld(),
                      GetId().IsEmpty() ? host::Shutter{} : shutter);
  changed_ = Changed::kYes;
  CountSync(counter_, GetId());
}

math::Transformd<math::Camera, math::World> CameraPrim::CameraToWorld() const {
  return TransformOf<math::Camera, math::World>(GetTransform());
}

host::Camera CameraPrim::Converted(
    std::span<const math::Transformd<math::Camera, math::World>>
        camera_to_world) const {
  // Lengths are in the stage's units, the apertures and focal length too once
  // Hydra has read them: UsdGeomCamera authors those in tenths of a scene
  // unit, and usdImaging divides them by 10 as it hands them to Hydra.
  const auto meters = [this](float length) {
    return ToMeters(SceneUnits<float>(length), meters_per_unit_);
  };
  const pxr::GfRange1f& clipping = GetClippingRange();
  return {
      .path = GetId().GetString(),
      .projection = GetProjection() == pxr::HdCamera::Orthographic
                        ? host::Projection::kOrthographic
                        : host::Projection::kPerspective,
      .camera_to_world =
          TransformsInMeters<math::Camera>(camera_to_world, meters_per_unit_),
      .focal_length = meters(GetFocalLength()),
      .aperture =
          {
              meters(GetHorizontalAperture()),
              meters(GetVerticalAperture()),
          },
      .aperture_offset =
          {
              meters(GetHorizontalApertureOffset()),
              meters(GetVerticalApertureOffset()),
          },
      .clipping_range = {meters(clipping.GetMin()), meters(clipping.GetMax())},
      .f_stop = static_cast<double>(GetFStop()),
      .focus_distance = meters(GetFocusDistance()),
      .exposure_scale = GetLinearExposureScale(),
  };
}

void CameraPrim::Place(const host::Shutter& shutter) {
  const SampledTransform camera_to_world =
      ResampleTransform(transform_samples_, CameraToWorld(), shutter);
  motion_outcome_ = camera_to_world.outcome;
  camera_ = Converted(camera_to_world.motion);
}

host::Camera CameraPrim::Sampled(const host::Shutter& shutter) const {
  return Converted(
      ResampleTransform(transform_samples_, CameraToWorld(), shutter).motion);
}

host::Camera CameraPrim::AtFrame() const {
  const std::array<math::Transformd<math::Camera, math::World>, 1> at_frame{
      CameraToWorld(),
  };
  return Converted(at_frame);
}

void CameraPrim::FreeHostCopy() {
  camera_ = {};
  changed_ = Changed::kNo;
}

}  // namespace umbra::delegate::internal
