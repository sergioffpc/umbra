// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a camera is read, and placed over the shutter.
// include/umbra/render/frontend/delegate/camera_prim.h says what a camera is,
// and why the two are apart.
//
// 1. Sync has HdCamera, Hydra's class, read the camera's attributes: focal
//    length and aperture, f-number, focus distance, clipping planes and
//    exposure scale. It then reads the camera's transform at the times that
//    Hydra gives over the camera's own shutter.
// 2. Once the render's shutter is known, Place computes the transform at
//    equally spaced times over it
//    (include/umbra/render/frontend/delegate/motion_samples.h).
// 3. Converted turns every length into meters, also the moves of the
//    transforms. The f-number and the exposure scale have no unit, and stay as
//    they are. An exposure scale that is not finite and positive becomes 1
//    (ExposureFault).

#include "umbra/render/frontend/delegate/camera_prim.h"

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

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/render/frontend/delegate/gf.h"
#include "umbra/render/frontend/delegate/meters.h"
#include "umbra/render/frontend/delegate/motion.h"
#include "umbra/render/frontend/delegate/sync_counter.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::delegate {

CameraPrim::CameraPrim(const pxr::SdfPath& prim_id,
                       SyncCounter* UMBRA_NULLABLE counter,
                       MetersPerUnit meters_per_unit)
    : pxr::HdCamera(prim_id),
      counter_(counter),
      meters_per_unit_(meters_per_unit) {}

void CameraPrim::Sync(pxr::HdSceneDelegate* scene_delegate,
                      pxr::HdRenderParam* UMBRA_NULLABLE render_param,
                      pxr::HdDirtyBits* dirty_bits) {
  const SyncTimer timer(counter_, contract::metric::PrimType::kCamera);
  // HdCamera::Sync clears the bits.
  const pxr::HdDirtyBits bits = *dirty_bits;
  pxr::HdCamera::Sync(scene_delegate, render_param, dirty_bits);
  if ((bits & pxr::HdCamera::DirtyParams) != 0U && !GetId().IsEmpty()) {
    exposure_f_stop_ =
        scene_delegate
            ->GetCameraParamValue(GetId(), pxr::HdCameraTokens->exposureFStop)
            .GetWithDefault<float>(1.0F);
  }
  // A fallback camera has no path, so it has no samples to give.
  transform_samples_ =
      SampleTransform(*scene_delegate, GetId(), CameraToWorld(),
                      GetId().IsEmpty() ? scene::Shutter{} : OwnShutter());
  changed_ = Changed::kYes;
  CountSync(counter_, GetId());
}

scene::Shutter CameraPrim::OwnShutter() const {
  return {
      .open = base::quantity::FrameOffset(GetShutterOpen()),
      .close = base::quantity::FrameOffset(GetShutterClose()),
  };
}

base::math::Transformd<base::math::Camera, base::math::World>
CameraPrim::CameraToWorld() const {
  return TransformOf<base::math::Camera, base::math::World>(GetTransform());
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

scene::Camera CameraPrim::Converted(
    std::span<
        const base::math::Transformd<base::math::Camera, base::math::World>>
        camera_to_world) const {
  // Lengths are in the stage's units. So are the aperture and the focal length,
  // once Hydra has read them. A stage gives those two in tenths of its unit,
  // since a camera's are usually told in millimeters. usdImaging divides them
  // by 10 for Hydra.
  const auto meters = [this](float units) {
    return ToMeters(SceneUnits<float>(units), meters_per_unit_);
  };
  const pxr::GfRange1f& clipping = GetClippingRange();
  return {
      .path = GetId().GetString(),
      .projection = GetProjection() == pxr::HdCamera::Orthographic
                        ? scene::Projection::kOrthographic
                        : scene::Projection::kPerspective,
      .camera_to_world = TransformsInMeters<base::math::Camera>(
          camera_to_world, meters_per_unit_),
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

void CameraPrim::Place(const scene::Shutter& shutter) {
  const SampledTransform camera_to_world =
      ResampleTransform(transform_samples_, CameraToWorld(), shutter);
  motion_outcome_ = camera_to_world.outcome;
  camera_ = Converted(camera_to_world.motion);
}

scene::Camera CameraPrim::Sampled(const scene::Shutter& shutter) const {
  return Converted(
      ResampleTransform(transform_samples_, CameraToWorld(), shutter).motion);
}

scene::Camera CameraPrim::AtFrame() const {
  const std::array<
      base::math::Transformd<base::math::Camera, base::math::World>, 1>
      at_frame{
          CameraToWorld(),
  };
  return Converted(at_frame);
}

void CameraPrim::FreeHostCopy() {
  camera_ = {};
  changed_ = Changed::kNo;
}

}  // namespace umbra::render::frontend::delegate
