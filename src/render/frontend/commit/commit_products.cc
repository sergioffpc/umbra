// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the render products of the render settings are committed.
// include/umbra/render/frontend/commit/commit_products.h says what a product
// is, and how it frames its camera.
// include/umbra/contract/product/settings_products.h holds the rules that
// convert the settings into products.
//
// 1. Describe the synced settings prim to the product module, which converts it
//    into products. Each product's file is its productName, with the frame's
//    number put in. The file names the product in the render's lines. The
//    coordinator node writes the file, on its own machine.
// 2. Tally the render vars the conversion left out. Also tally the lpe and
//    primvar vars it kept, which every device renders as 0.
// 3. Index each product's camera, so that the devices hold it. Settings that
//    name no product have an implicit one, which sees through the settings'
//    camera.
// 4. From the camera's transform at the frame, give the product its
//    worldToCamera and worldToNDC, and its file's pixel aspect ratio.

#include "umbra/render/frontend/commit/commit_products.h"

#include <pxr/base/tf/token.h>
#include <pxr/usd/sdf/path.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/plural.h"
#include "umbra/base/math/projection.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/render_vars.h"
#include "umbra/contract/product/settings_products.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/frontend/commit/commit.h"
#include "umbra/render/frontend/commit/commit_cameras.h"
#include "umbra/render/frontend/commit/commit_warnings.h"
#include "umbra/render/frontend/commit/views.h"
#include "umbra/render/frontend/delegate/hydra.h"
#include "umbra/render/frontend/delegate/render_settings.h"
#include "umbra/render/frontend/delegate/render_settings_prim.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::commit {
std::optional<delegate::RenderVarSource> SourceOf(
    const pxr::TfToken& source_type, std::string_view source_name) {
  return contract::product::SourceOf(source_type.GetString(), source_name);
}

namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// Warns of the render vars of `vars`, which are `what`, and then says
// `consequence`. With what "not supported" and consequence "left out":
//
//   warning: usd: 3 render vars not supported (primId, first in
//   /Render/beauty); left out
void ReportVars(const Tally& vars, std::string_view what,
                std::string_view consequence, Warnings& warnings) {
  if (vars.IsEmpty()) {
    return;
  }
  const std::uint64_t count = vars.count().Value();
  warnings.Warn(std::format(
      "{} {} {} ({}, {}in {}); {}", count,
      base::diagnostic::Plural(count, "render var", "render vars"), what,
      vars.detail(), base::diagnostic::Plural(count, "", "first "),
      vars.first_path(), consequence));
}

// Gives `product` its file's pixel aspect ratio and the transforms of its
// camera at the frame, `at_frame`. Fails with kInvalidArgument, naming
// `owner`, when the camera's transform is singular. The transform takes
// points from the camera to the world, and worldToCamera undoes it. The
// determinant is the factor by which a transform scales volumes. When it is
// 0, the transform flattens the scene, and nothing can undo that. A
// determinant that is not finite is refused too.
std::expected<void, Error> PlaceCamera(delegate::RenderProduct& product,
                                       const scene::Camera& at_frame,
                                       std::string_view owner) {
  const base::math::Transformd<base::math::Camera, base::math::World>&
      camera_to_world = at_frame.camera_to_world.at(0);
  // Without an inverse, there is no world-to-camera transform to record.
  const double determinant = base::math::Determinant(camera_to_world);
  if (!std::isfinite(determinant) || determinant == 0.0) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("{}: the transform of its camera {} at the frame is "
                          "singular",
                          owner, at_frame.path)));
  }
  // A view of the camera at the frame, for the camera model's projection.
  // Its id is unused.
  const contract::prim::Camera view =
      ChangeSetBuilder::CameraOf(contract::prim::CameraId{}, at_frame);
  const base::math::Transformd<base::math::World, base::math::Camera>
      world_to_camera = base::math::Inverse(camera_to_world);
  product.world_to_camera = world_to_camera;
  // Row vectors: world-to-camera applies first, then the projection.
  product.world_to_ndc =
      world_to_camera *
      backend::camera::CameraToNdc(view, contract::product::ImageOf(product));
  // The aperture, conformed to the image, may squeeze the pixels. The file
  // records the pixel aspect ratio that results.
  product.file_pixel_aspect_ratio =
      static_cast<float>(contract::product::ConformAperture(
                             at_frame.aperture, product.resolution,
                             static_cast<double>(product.pixel_aspect_ratio),
                             product.aspect_ratio_conform_policy)
                             .pixel_aspect_ratio);
  return {};
}

// Counts into `zero` the lpe and primvar vars of `product`, which every
// device leaves at 0.
void CountZero(const delegate::RenderProduct& product, Tally& zero) {
  for (const delegate::RenderVar& var : product.vars) {
    if (contract::product::RenderVarOf(var.source).kind ==
        contract::product::RenderVarKind::kNamed) {
      zero.Add(pxr::SdfPath(product.path), var.source_name);
    }
  }
}

}  // namespace

void ProductConverter::Report(Warnings& warnings) const {
  ReportVars(unsupported_, "not supported", "left out", warnings);
  ReportVars(zero_, "rendered as 0",
             "umbra renders only color, depth, normal and albedo", warnings);
}

void ProductConverter::Count(
    const contract::product::SettingsProducts& converted) {
  for (const contract::product::LeftOutVar& var : converted.left_out) {
    unsupported_.Add(pxr::SdfPath(var.product), var.what);
  }
  for (const delegate::RenderProduct& product : converted.products) {
    CountZero(product, zero_);
  }
}

std::expected<void, Error> ProductConverter::SeeThrough(
    delegate::RenderProduct& product, const pxr::SdfPath& camera_path,
    std::string_view owner) {
  const auto camera = cameras_->Index(camera_path, owner);
  if (!camera.has_value()) {
    return std::unexpected(camera.error());
  }
  product.camera = *camera;
  return PlaceCamera(product, cameras_->Prim(camera_path).AtFrame(), owner);
}

std::expected<std::vector<delegate::RenderProduct>, Error>
ProductConverter::Products(const delegate::RenderSettingsPrim& settings,
                           contract::prim::CameraId camera) {
  auto converted = contract::product::ProductsOf(
      delegate::DescriptionOf(settings),
      {.scene = inputs_->scene_path, .time_code = inputs_->time_code},
      inputs_->crop);
  if (!converted.has_value()) {
    return std::unexpected(converted.error());
  }
  Count(*converted);
  std::vector<delegate::RenderProduct>& products = converted->products;
  if (settings.GetRenderProducts().empty()) {
    // The implicit product sees through the settings' camera, which the
    // commit indexed as `camera`.
    delegate::RenderProduct& implicit = products.at(0);
    implicit.camera = camera;
    if (auto placed = PlaceCamera(
            implicit, cameras_->Prim(settings.CameraPath()).AtFrame(),
            std::format("render settings {}", inputs_->settings.GetString()));
        !placed.has_value()) {
      return std::unexpected(placed.error());
    }
    return std::move(products);
  }
  if (auto seen = SeeThroughEach(products, settings); !seen.has_value()) {
    return std::unexpected(seen.error());
  }
  return std::move(products);
}

std::expected<void, Error> ProductConverter::SeeThroughEach(
    std::vector<delegate::RenderProduct>& products,
    const delegate::RenderSettingsPrim& settings) {
  const auto& authored_products = settings.GetRenderProducts();
  auto authored_product = authored_products.begin();
  for (delegate::RenderProduct& product : products) {
    while (authored_product != authored_products.end() &&
           authored_product->productPath.GetString() != product.path) {
      ++authored_product;
    }
    UMBRA_ASSERT(authored_product != authored_products.end(),
                 "a product has no prim among the settings' products");
    const auto& authored = *authored_product;
    if (auto seen = SeeThrough(
            product, authored.cameraPath,
            std::format("render product {}", authored.productPath.GetString()));
        !seen.has_value()) {
      return std::unexpected(seen.error());
    }
  }
  return {};
}

}  // namespace umbra::render::frontend::commit
