// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render products of the render settings that a commit commits, as the
// render writes them. Each product has a file, a framing, render vars and
// samples per pixel. They stay on the host. They reach the devices as frame
// parameters, not in the change set.
//
// A product frames the image through its camera
// (include/umbra/device/image.h):
// - its resolution and dataWindowNDC give the pixels it renders;
// - its pixel aspect ratio and conform policy fit the camera's aperture to
//   the image.
//
// The file records the product's worldToCamera and worldToNDC. They come
// from the camera model (include/umbra/camera/camera_rays.h).
// include/umbra/render/render_vars.h says what each render var holds.

#pragma once

#include <pxr/base/tf/token.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <expected>
#include <optional>
#include <string_view>
#include <vector>

#include "commit.h"
#include "commit_cameras.h"
#include "commit_warnings.h"
#include "hydra.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/device/render_data.h"
#include "umbra/render/settings_products.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// The quantity of a render var of `source_type` whose source is
// `source_name`. It is none when umbra has no such var. An lpe or primvar
// var has a quantity, unchecked. So does a raw var that umbra knows. An
// intrinsic var has none, since UsdRender leaves intrinsic vars
// unimplemented.
[[nodiscard]] std::optional<RenderVarSource> SourceOf(
    const pxr::TfToken& source_type, std::string_view source_name);

// Converts the products of the render settings, as the render writes them.
// Tallies their render vars that umbra does not render.
class ProductConverter {
 public:
  ProductConverter(const CommitInputs& inputs UMBRA_LIFETIMEBOUND,
                   Cameras& cameras UMBRA_LIFETIMEBOUND)
      : inputs_(&inputs), cameras_(&cameras) {}

  // The products of `settings`, as the render module converts them
  // (include/umbra/render/settings_products.h). Settings with no products
  // have an implicit one, of one color var, seen through `camera`, the
  // settings' camera. Each product has:
  // - its file, its framing, its render vars and its samples per pixel;
  // - its camera, with the id the cameras give it;
  // - its camera's transforms at the frame.
  //
  // The render vars umbra does not render are left out. The lpe and
  // primvar vars are rendered as 0. Fails as render::ProductsOf does. Also
  // fails with kInvalidArgument when a product's camera is not a Camera, or
  // its transform at the frame is singular.
  [[nodiscard]] std::expected<std::vector<RenderProduct>, core::Error> Products(
      const RenderSettingsPrim& settings, device::CameraId camera);

  // Reports one warning for the render vars left out, and one for those
  // rendered as 0. The first reads:
  //
  //   warning: usd: 3 render vars not supported (primId, first in
  //   /Render/beauty); left out
  void Report(Warnings& warnings) const;

 private:
  // Counts the render vars that `converted` left out. Also counts those of
  // its products that every device leaves at 0.
  void Count(const render::SettingsProducts& converted);
  // Gives `product` the id of the camera at `camera_path`, and that camera's
  // transforms at the frame. `owner` names the product in errors. Fails as
  // Cameras::Index does, and when the transform is singular.
  [[nodiscard]] std::expected<void, core::Error> SeeThrough(
      RenderProduct& product, const pxr::SdfPath& camera_path,
      std::string_view owner);

  // The settings' path, the scene's file and the frame, for file names and
  // messages.
  const CommitInputs* inputs_;
  // The cameras, which index each product's camera.
  Cameras* cameras_;
  // The render vars left out, counted by product, with their source's name.
  Tally unsupported_;
  // The lpe and primvar render vars, which every device leaves at 0.
  Tally zero_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
