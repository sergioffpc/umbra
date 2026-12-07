// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render products of the render settings a commit commits, as the
// render writes them: each product's file, its framing, its render vars and
// its samples per pixel, which stay on the host and reach the devices as
// frame parameters, not in the change set.
//
// A product frames the image through its camera: its resolution and
// dataWindowNDC give the pixels it renders, and its pixel aspect ratio and
// conform policy fit the camera's aperture to the image. See
// include/umbra/device/image.h. Its worldToCamera and worldToNDC, which
// the file records, come from the camera model; see
// include/umbra/device/camera_rays.h. What each render var holds is in
// include/umbra/render/render_vars.h.

#ifndef UMBRA_DELEGATE_COMMIT_PRODUCTS_H_
#define UMBRA_DELEGATE_COMMIT_PRODUCTS_H_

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

// The quantity of a var of `source_type` whose source is `source_name`, or
// none when umbra has no such var: an lpe or primvar var, unchecked, or a
// raw var umbra knows. An intrinsic var, which UsdRender leaves
// unimplemented, has none.
[[nodiscard]] std::optional<RenderVarSource> SourceOf(
    const pxr::TfToken& source_type, std::string_view source_name);

// Converts the products of the render settings, as the render writes them,
// and tallies their vars that umbra does not render.
class ProductConverter {
 public:
  ProductConverter(const CommitInputs& inputs UMBRA_LIFETIMEBOUND,
                   Cameras& cameras UMBRA_LIFETIMEBOUND)
      : inputs_(&inputs), cameras_(&cameras) {}

  // The products of `settings`, or their implicit one, of one color var,
  // seen through `camera`, the settings' camera, as the render module
  // converts them (include/umbra/render/settings_products.h): each with its
  // file, its framing, its vars and its samples per pixel, and its camera's
  // transforms at the frame, its camera given an id by the cameras. The vars
  // umbra does not render are left out, and the lpe and primvar vars
  // rendered as 0. Fails as render::ProductsOf does, and with
  // kInvalidArgument when a product's camera is not a Camera or its
  // transform at the frame is singular.
  [[nodiscard]] std::expected<std::vector<RenderProduct>, core::Error> Products(
      const RenderSettingsPrim& settings, device::CameraId camera);

  // "warning: usd: 3 render vars not supported (primId, first in
  // /Render/beauty); left out", and one of the vars rendered as 0.
  void Report(Warnings& warnings) const;

 private:
  // Counts the vars `converted` left out, and those of its products that
  // every device leaves at 0.
  void Count(const render::SettingsProducts& converted);
  // Gives `product` the id of the camera at `camera_path`, which `owner`
  // names, and that camera's transforms at the frame. Fails as
  // Cameras::Index does, and when the transform is singular.
  [[nodiscard]] std::expected<void, core::Error> SeeThrough(
      RenderProduct& product, const pxr::SdfPath& camera_path,
      std::string_view owner);

  // The settings' path, the scene's file and the frame, for file names and
  // messages.
  const CommitInputs* inputs_;
  // The cameras, which index each product's camera.
  Cameras* cameras_;
  // The vars left out, counted by product with their source's name.
  Tally unsupported_;
  // The lpe and primvar vars, which every device leaves at 0.
  Tally zero_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_COMMIT_PRODUCTS_H_
