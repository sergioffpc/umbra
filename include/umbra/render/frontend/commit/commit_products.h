// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render products of a frame: the image files that it writes, as the render
// settings ask for them. This file turns the synced settings into products, and
// ties each one to its camera.
//
// A render product has a file, a framing, render vars and a number of samples
// per pixel. A render var is one quantity stored for each pixel, such as the
// color or the depth. include/umbra/contract/product/render_vars.h explains
// products and vars, and says what each var holds. The products stay on the
// host. The devices learn of them through the frame parameters, not through the
// change set (include/umbra/contract/product/frame_parameters.h).
//
// Framing. The framing says which part of the camera's picture lands on which
// pixels (include/umbra/contract/product/image.h):
//
// - the resolution and the dataWindowNDC give the pixels that the product
//   renders;
// - the pixel aspect ratio and the conform policy fit the camera's aperture to
//   the image, when one is wider than the other.
//
// What the file records. A program that reads the image later may have to know
// where a point of the scene lands in it, for example to place a drawn object
// into the picture. So the file holds two transforms. worldToCamera takes a
// point of the scene to where the camera sees it, and worldToNDC on to its
// place in the image, as a fraction of the width and the height. Both come from
// the camera model (include/umbra/render/backend/camera/camera_rays.h).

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
// `source_name`, or none when umbra has no such var:
// - an lpe or primvar var has one, and its name is not checked;
// - a raw var has one when umbra knows its name;
// - an intrinsic var has none, since UsdRender leaves intrinsic vars
//   unimplemented.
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
  // Camera, or its transform at the frame is singular, which means that no
  // transform undoes it.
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
  // Gives each of `products`, those of `settings` that the crop leaves, its
  // camera as SeeThrough does. A crop may leave out some products, so each
  // finds its prim by its path. The products keep the prims' order. Fails as
  // SeeThrough does.
  [[nodiscard]] std::expected<void, base::core::Error> SeeThroughEach(
      std::vector<delegate::RenderProduct>& products,
      const delegate::RenderSettingsPrim& settings);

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
