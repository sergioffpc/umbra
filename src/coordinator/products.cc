// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator converts the products of the render settings, by the
// render delegate's rules (src/delegate/commit_products.cc), from what
// UsdRender reads without Hydra.
//
// 1. Settings with no products render one implicit product, named after
//    the scene's file, of one half color var, framed as the settings are.
// 2. Every other product needs orderedVars and a camera; its file, the
//    frame expanded and resolved against the directory unless absolute, is
//    prepared for writing.
// 3. Each var is matched to the quantity umbra renders for it by its
//    sourceType and sourceName, its channels and channel type from its
//    dataType; a var with none is left out. A product left with no var
//    fails.
// 4. umbra:samplesPerPixel comes from the product, else the settings, else
//    the default of 64; one that is not an int above 0 fails.
// 5. The data window, in pixels, is found from the dataWindowNDC.

#include "umbra/coordinator/products.h"

#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/device/image.h"
#include "umbra/ext/usd/render_settings.h"
#include "umbra/render/outputs.h"
#include "umbra/render/render_product.h"
#include "umbra/render/render_vars.h"

namespace umbra::coordinator {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;
using ::umbra::render::RenderProduct;

// The samples per pixel `authored` on the prim at `path`: none when it
// authors none. Fails with kInvalidArgument when it is not an int above 0.
std::expected<std::optional<std::uint32_t>, Error> Authored(
    const ext::usd::AuthoredValue<std::int32_t>& authored,
    std::string_view path) {
  if (authored.authored == ext::usd::Authored::kNo) {
    return std::nullopt;
  }
  if (authored.authored == ext::usd::Authored::kOtherType ||
      authored.value <= 0) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("{}: umbra:samplesPerPixel must be an int above 0", path)));
  }
  return static_cast<std::uint32_t>(authored.value);
}

// The samples per pixel of a product authoring `product` on `product_path`,
// of settings authoring `settings` on `settings_path`.
std::expected<std::uint32_t, Error> SamplesPerPixel(
    const ext::usd::AuthoredValue<std::int32_t>& product,
    std::string_view product_path,
    const ext::usd::AuthoredValue<std::int32_t>& settings,
    std::string_view settings_path) {
  const auto own = Authored(product, product_path);
  if (!own.has_value()) {
    return std::unexpected(own.error());
  }
  if (own->has_value()) {
    return **own;
  }
  return Authored(settings, settings_path)
      .transform([](std::optional<std::uint32_t> value) {
        return value.value_or(RenderProduct().samples_per_pixel);
      });
}

// A product of `framing`, with no vars, for `file`, prepared for writing,
// its window found; fails, naming `owner`, as ProductsOf says.
std::expected<RenderProduct, Error> Framed(std::string file,
                                           const ext::usd::Framing& framing,
                                           std::string_view owner) {
  if (auto prepared = render::PrepareOutput(file); !prepared.has_value()) {
    return std::unexpected(prepared.error());
  }
  RenderProduct product;
  product.file = std::move(file);
  product.resolution = framing.resolution;
  product.pixel_aspect_ratio = framing.pixel_aspect_ratio;
  product.data_window_ndc = framing.data_window_ndc;
  product.window =
      device::PixelWindowOf(product.resolution, product.data_window_ndc);
  product.motion_blur = framing.motion_blur == ext::usd::MotionBlur::kEnabled
                            ? device::MotionBlur::kEnabled
                            : device::MotionBlur::kDisabled;
  product.depth_of_field =
      framing.depth_of_field == ext::usd::DepthOfField::kEnabled
          ? device::DepthOfField::kEnabled
          : device::DepthOfField::kDisabled;
  product.file_pixel_aspect_ratio = framing.pixel_aspect_ratio;
  if (product.window.IsEmpty()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format(
            "{}: its dataWindowNDC ({}, {}, {}, {}) holds no pixel "
            "of its {}x{} resolution",
            owner, product.data_window_ndc.at(0), product.data_window_ndc.at(1),
            product.data_window_ndc.at(2), product.data_window_ndc.at(3),
            product.resolution.at(0), product.resolution.at(1))));
  }
  return product;
}

// The vars of `product` umbra renders, in its order.
std::vector<render::RenderVar> VarsOf(
    const ext::usd::SettingsProduct& product) {
  std::vector<render::RenderVar> vars;
  for (const ext::usd::SettingsVar& var : product.vars) {
    // A var without a sourceName is the quantity it is named after.
    const std::string source_name =
        var.source_name.empty() ? var.name : var.source_name;
    const auto source = render::SourceOf(var.source_type, source_name);
    if (!source.has_value()) {
      continue;
    }
    const auto channels = render::VarChannels(*source, var.data_type);
    if (!channels.has_value()) {
      continue;
    }
    const bool named =
        render::RenderVarOf(*source).kind == render::RenderVarKind::kNamed;
    vars.push_back({
        .name = var.name,
        .source = *source,
        .source_name = named ? source_name : std::string(),
        .type = render::ChannelTypeOf(
            var.data_type_authored == ext::usd::Authored::kValue
                ? std::optional<std::string_view>(var.data_type)
                : std::nullopt),
        .channels = *channels,
    });
  }
  return vars;
}

// The product `product` of the settings at `settings_path`, which author
// `settings_samples`, placed by `place`.
std::expected<RenderProduct, Error> Convert(
    const ext::usd::SettingsProduct& product, std::string_view settings_path,
    const ext::usd::AuthoredValue<std::int32_t>& settings_samples,
    const ProductPlace& place) {
  const std::string owner = std::format("render product {}", product.path);
  if (product.vars.empty()) {
    return std::unexpected(Error(ErrorCode::kInvalidArgument,
                                 std::format("{} has no orderedVars", owner)));
  }
  if (product.camera.empty()) {
    return std::unexpected(Error(ErrorCode::kInvalidArgument,
                                 std::format("{} has no camera", owner)));
  }
  auto framed = Framed(
      render::InDirectory(place.directory,
                          render::ExpandFrame(product.name, place.frame)),
      product.framing, owner);
  if (!framed.has_value()) {
    return std::unexpected(framed.error());
  }
  framed->path = product.path;
  framed->vars = VarsOf(product);
  if (framed->vars.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("{} has no var umbra renders", owner)));
  }
  const auto samples = SamplesPerPixel(product.samples_per_pixel, product.path,
                                       settings_samples, settings_path);
  if (!samples.has_value()) {
    return std::unexpected(samples.error());
  }
  framed->samples_per_pixel = *samples;
  return framed;
}

// The implicit product of `settings`, which name no products.
std::expected<RenderProduct, Error> Implicit(
    const ext::usd::SettingsPrim& settings, const ProductPlace& place) {
  const std::string owner = std::format("render settings {}", settings.path);
  if (settings.camera.empty()) {
    return std::unexpected(Error(ErrorCode::kInvalidArgument,
                                 std::format("{} have no camera", owner)));
  }
  auto framed = Framed(
      render::InDirectory(place.directory, render::ImplicitProductFile(
                                               place.scene, place.frame)),
      settings.framing, owner);
  if (!framed.has_value()) {
    return std::unexpected(framed.error());
  }
  framed->path = settings.path;
  framed->vars.push_back({
      .name = "color",
      .source = render::RenderVarSource::kColor,
      .source_name = {},
      .type = render::ChannelType::kHalf,
      .channels = render::RenderVarOf(render::RenderVarSource::kColor).channels,
  });
  const auto samples =
      SamplesPerPixel({}, {}, settings.samples_per_pixel, settings.path);
  if (!samples.has_value()) {
    return std::unexpected(samples.error());
  }
  framed->samples_per_pixel = *samples;
  return framed;
}

}  // namespace

std::expected<std::vector<RenderProduct>, Error> ProductsOf(
    const ext::usd::SettingsPrim& settings, const ProductPlace& place) {
  std::vector<RenderProduct> products;
  if (settings.products.empty()) {
    auto implicit = Implicit(settings, place);
    if (!implicit.has_value()) {
      return std::unexpected(implicit.error());
    }
    products.push_back(std::move(*implicit));
    return products;
  }
  for (const ext::usd::SettingsProduct& product : settings.products) {
    auto converted =
        Convert(product, settings.path, settings.samples_per_pixel, place);
    if (!converted.has_value()) {
      return std::unexpected(converted.error());
    }
    products.push_back(std::move(*converted));
  }
  return products;
}

}  // namespace umbra::coordinator
