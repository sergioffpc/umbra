// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The sync and the placement of a Camera prim. src/delegate/camera_prim.h
// summarizes the physical camera, and include/umbra/camera/camera_rays.h
// explains it.
//
// 1. Sync lets HdCamera read the camera's attributes: focal length and
//    apertures, already in the stage's units, f-stop, focus distance,
//    clipping range and exposure scale. Sync then samples the camera's
//    transform over its own shutter.
// 2. Once the render's shutter is known, Place resamples those samples to
//    equally spaced times over it (see src/delegate/motion_samples.h).
// 3. Converted scales every length into meters, the translations of the
//    transforms among them. The f-number and the exposure scale have no
//    unit, and stay as they are. An exposure scale that is not finite and
//    positive becomes 1 (ExposureFault).

#include "camera_prim.h"

#include <pxr/base/gf/range1f.h>
#include <pxr/imaging/hd/camera.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/usd/sdf/path.h>

#include <array>
#include <cmath>
#include <format>
#include <optional>
#include <span>
#include <string>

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
  // HdCamera::Sync clears the bits.
  const pxr::HdDirtyBits bits = *dirty_bits;
  pxr::HdCamera::Sync(scene_delegate, render_param, dirty_bits);
  if ((bits & pxr::HdCamera::DirtyParams) != 0U && !GetId().IsEmpty()) {
    exposure_f_stop_ =
        scene_delegate
            ->GetCameraParamValue(GetId(), pxr::HdCameraTokens->exposureFStop)
            .GetWithDefault<float>(1.0F);
  }
  const host::Shutter shutter{
      .open = GetShutterOpen(),
      .close = GetShutterClose(),
  };
  // A fallback camera has no path, so it has no samples to give.
  transform_samples_ =
      SampleTransform(*scene_delegate, GetId(), CameraToWorld(),
                      GetId().IsEmpty() ? host::Shutter{} : shutter);
  changed_ = Changed::kYes;
  CountSync(counter_, GetId());
}

math::Transformd<math::Camera, math::World> CameraPrim::CameraToWorld() const {
  return TransformOf<math::Camera, math::World>(GetTransform());
}

std::optional<std::string> CameraPrim::ExposureFault() const {
  if (exposure_f_stop_ == 0.0F) {
    return "exposure:fStop is 0";
  }
  const float scale = GetLinearExposureScale();
  if (std::isfinite(scale) && scale > 0.0F) {
    return std::nullopt;
  }
  return std::format(
      "exposure, exposure:time, exposure:iso, exposure:fStop and "
      "exposure:responsivity give a scale of {}",
      scale);
}

host::Camera CameraPrim::Converted(
    std::span<const math::Transformd<math::Camera, math::World>>
        camera_to_world) const {
  // Lengths are in the stage's units. So are the apertures and focal length
  // once Hydra has read them. UsdGeomCamera authors those in tenths of a
  // stage unit, and usdImaging divides them by 10 for Hydra.
  const auto meters = [this](float units) {
    return ToMeters(SceneUnits<float>(units), meters_per_unit_);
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
      .exposure_scale =
          ExposureFault().has_value() ? 1.0F : GetLinearExposureScale(),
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
