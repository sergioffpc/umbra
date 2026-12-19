// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the render products of the render settings are committed.
// src/delegate/commit_products.h says what a product is, and how it frames
// its camera. include/umbra/render/settings_products.h holds the rules that
// convert the settings into products.
//
// 1. Describe the synced settings prim to the render module, which
//    converts it into products. Each product's file is its productName,
//    with the frame expanded. The file names the product in the render's
//    lines. The coordinator node writes the file, on its own machine.
// 2. Tally the render vars the conversion left out. Also tally the lpe and
//    primvar vars it kept, which every device renders as 0.
// 3. Index each product's camera, so that the devices hold it. The
//    implicit product sees through the settings' camera.
// 4. From the camera's transforms at the frame, give the product its
//    worldToCamera and worldToNDC, and its file's pixel aspect ratio.

#include "commit_products.h"

#include <pxr/base/tf/token.h>
#include <pxr/usd/sdf/path.h>

#include <cmath>
#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>
#include <vector>

#include "commit.h"
#include "commit_cameras.h"
#include "commit_warnings.h"
#include "host_copy.h"
#include "hydra.h"
#include "render_settings_prim.h"
#include "umbra/camera/camera_rays.h"
#include "umbra/core/error.h"
#include "umbra/core/plural.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/device/image.h"
#include "umbra/device/render_data.h"
#include "umbra/math/projection.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/render/render_vars.h"
#include "umbra/render/settings_products.h"
#include "views.h"

namespace umbra::delegate::internal {
std::optional<RenderVarSource> SourceOf(const pxr::TfToken& source_type,
                                        std::string_view source_name) {
  return render::SourceOf(source_type.GetString(), source_name);
}

namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// Warns of the render vars of `vars`, which are `what`, and then says
// `consequence`. With what "not supported" and consequence "left out":
//
//   warning: usd: 3 render vars not supported (primId, first in
//   /Render/beauty); left out
void ReportVars(const Tally& vars, std::string_view what,
                std::string_view consequence, Warnings& warnings) {
  const std::size_t count = vars.count();
  if (count == 0) {
    return;
  }
  warnings.Warn(std::format(
      "{} {} {} ({}, {}in {}); {}", count,
      core::Plural(count, "render var", "render vars"), what, vars.detail(),
      core::Plural(count, "", "first "), vars.first_path(), consequence));
}

// Gives `product` its file's pixel aspect ratio and the transforms of its
// camera at the frame, `at_frame`. Fails with kInvalidArgument, naming
// `owner`, when the camera's transform is singular. A singular transform
// has a determinant that is 0 or not finite. It has no inverse to be the
// product's worldToCamera.
std::expected<void, Error> PlaceCamera(RenderProduct& product,
                                       const host::Camera& at_frame,
                                       std::string_view owner) {
  const math::Transformd<math::Camera, math::World>& camera_to_world =
      at_frame.camera_to_world.at(0);
  // A transform with no inverse maps the scene onto a plane or a point. No
  // world-to-camera transform exists to record.
  const double determinant = math::Determinant(camera_to_world);
  if (!std::isfinite(determinant) || determinant == 0.0) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("{}: the transform of its camera {} at the frame is "
                          "singular",
                          owner, at_frame.path)));
  }
  // A view of the camera at the frame, for the camera model's projection.
  // Its id is unused.
  const device::Camera view =
      ChangeSetBuilder::CameraOf(device::CameraId{}, at_frame);
  const math::Transformd<math::World, math::Camera> world_to_camera =
      math::Inverse(camera_to_world);
  product.world_to_camera = world_to_camera;
  // Row vectors: world-to-camera applies first, then the projection.
  product.world_to_ndc =
      world_to_camera * camera::CameraToNdc(view, render::ImageOf(product));
  // The aperture, conformed to the image, may squeeze the pixels. The file
  // records the pixel aspect ratio that results.
  product.file_pixel_aspect_ratio = static_cast<float>(
      device::ConformAperture(at_frame.aperture, product.resolution,
                              static_cast<double>(product.pixel_aspect_ratio),
                              product.aspect_ratio_conform_policy)
          .pixel_aspect_ratio);
  return {};
}

// Counts into `zero` the lpe and primvar vars of `product`, which every
// device leaves at 0.
void CountZero(const RenderProduct& product, Tally& zero) {
  for (const RenderVar& var : product.vars) {
    if (render::RenderVarOf(var.source).kind == render::RenderVarKind::kNamed) {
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

void ProductConverter::Count(const render::SettingsProducts& converted) {
  for (const render::LeftOutVar& var : converted.left_out) {
    unsupported_.Add(pxr::SdfPath(var.product), var.what);
  }
  for (const RenderProduct& product : converted.products) {
    CountZero(product, zero_);
  }
}

std::expected<void, Error> ProductConverter::SeeThrough(
    RenderProduct& product, const pxr::SdfPath& camera_path,
    std::string_view owner) {
  const auto camera = cameras_->Index(camera_path, owner);
  if (!camera.has_value()) {
    return std::unexpected(camera.error());
  }
  product.camera = *camera;
  return PlaceCamera(product, cameras_->Prim(camera_path).AtFrame(), owner);
}

std::expected<std::vector<RenderProduct>, Error> ProductConverter::Products(
    const RenderSettingsPrim& settings, device::CameraId camera) {
  auto converted = render::ProductsOf(
      DescriptionOf(settings),
      {.scene = inputs_->scene_path, .time_code = inputs_->time_code});
  if (!converted.has_value()) {
    return std::unexpected(converted.error());
  }
  Count(*converted);
  std::vector<RenderProduct>& products = converted->products;
  if (settings.GetRenderProducts().empty()) {
    // The implicit product sees through the settings' camera, which the
    // commit indexed as `camera`.
    RenderProduct& implicit = products.at(0);
    implicit.camera = camera;
    if (auto placed = PlaceCamera(
            implicit, cameras_->Prim(settings.CameraPath()).AtFrame(),
            std::format("render settings {}", inputs_->settings.GetString()));
        !placed.has_value()) {
      return std::unexpected(placed.error());
    }
    return std::move(products);
  }
  for (auto&& [product, authored] :
       std::views::zip(products, settings.GetRenderProducts())) {
    if (auto seen = SeeThrough(
            product, authored.cameraPath,
            std::format("render product {}", authored.productPath.GetString()));
        !seen.has_value()) {
      return std::unexpected(seen.error());
    }
  }
  return std::move(products);
}

}  // namespace umbra::delegate::internal
