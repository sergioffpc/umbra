// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render products of the render settings that a commit commits, as the
// render writes them. Each product has a file, a framing, render vars and
// samples per pixel. They stay on the host. They reach the devices as frame
// parameters, not in the change set.
//
// A product frames the image through its camera
// (include/umbra/contract/product/image.h):
// - its resolution and dataWindowNDC give the pixels it renders;
// - its pixel aspect ratio and conform policy fit the camera's aperture to
//   the image.
//
// The file records the product's worldToCamera and worldToNDC. They come
// from the camera model (include/umbra/render/backend/camera/camera_rays.h).
// include/umbra/contract/product/render_vars.h says what each render var holds.

#pragma once

#include <pxr/base/tf/token.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <expected>
#include <optional>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/settings_products.h"
#include "umbra/render/frontend/commit/commit.h"
#include "umbra/render/frontend/commit/commit_cameras.h"
#include "umbra/render/frontend/commit/commit_warnings.h"
#include "umbra/render/frontend/delegate/hydra.h"
#include "umbra/render/frontend/delegate/render_settings.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::commit {

// The quantity of a render var of `source_type` whose source is
// `source_name`. It is none when umbra has no such var. An lpe or primvar
// var has a quantity, unchecked. So does a raw var that umbra knows. An
// intrinsic var has none, since UsdRender leaves intrinsic vars
// unimplemented.
[[nodiscard]] std::optional<delegate::RenderVarSource> SourceOf(
    const pxr::TfToken& source_type, std::string_view source_name);

// Converts the products of the render settings, as the render writes them.
// Tallies their render vars that umbra does not render.
class ProductConverter {
 public:
  ProductConverter(const CommitInputs& inputs UMBRA_LIFETIMEBOUND,
                   Cameras& cameras UMBRA_LIFETIMEBOUND)
      : inputs_(&inputs), cameras_(&cameras) {}

  // The products of `settings`, as the product module converts them
  // (include/umbra/contract/product/settings_products.h). Settings with no
  // products have an implicit one, of one color var, seen through `camera`, the
  // settings' camera. Each product has:
  // - its file, its framing, its render vars and its samples per pixel;
  // - its camera, with the id the cameras give it;
  // - its camera's transforms at the frame.
  //
  // The render vars umbra does not render are left out. The lpe and
  // primvar vars are rendered as 0. Fails as contract::product::ProductsOf
  // does. Also fails with kInvalidArgument when a product's camera is not a
  // Camera, or its transform at the frame is singular.
  [[nodiscard]] std::expected<std::vector<delegate::RenderProduct>,
                              base::core::Error>
  Products(const delegate::RenderSettingsPrim& settings,
           contract::prim::CameraId camera);

  // Reports one warning for the render vars left out, and one for those
  // rendered as 0. The first reads:
  //
  //   warning: usd: 3 render vars not supported (primId, first in
  //   /Render/beauty); left out
  void Report(Warnings& warnings) const;

 private:
  // Counts the render vars that `converted` left out. Also counts those of
  // its products that every device leaves at 0.
  void Count(const contract::product::SettingsProducts& converted);
  // Gives `product` the id of the camera at `camera_path`, and that camera's
  // transforms at the frame. `owner` names the product in errors. Fails as
  // Cameras::Index does, and when the transform is singular.
  [[nodiscard]] std::expected<void, base::core::Error> SeeThrough(
      delegate::RenderProduct& product, const pxr::SdfPath& camera_path,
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

}  // namespace umbra::render::frontend::commit

UMBRA_ASSUME_NONNULL_END
