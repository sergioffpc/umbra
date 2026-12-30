// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a described RenderSettings prim becomes render products.
//
// 1. Each product's vars are sorted first, into those umbra renders and
//    those it leaves out. So the vars left out are listed even when a later
//    check fails the product. A var's quantity comes from render_vars.h's
//    table, by its sourceType and its sourceName. A var with no sourceName
//    uses its name.
// 2. A product's checks run in the order in which a user fixes them:
//    a. a var named as umbra names its own layers, which no product may hold;
//    b. what the product lacks: orderedVars, a camera, a var umbra renders;
//    c. its samples per pixel, its own checked before the settings';
//    d. its data window, found in pixels from its dataWindowNDC.
// 3. The implicit product takes the settings' framing and samples. It holds
//    one color var of half channels, the precision a displayed color needs.

#include "umbra/contract/product/settings_products.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/crop.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/product/outputs.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/product/render_vars.h"

namespace umbra::contract::product {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The samples per pixel `authored` on the prim at `path`; none when the prim
// authors none. Fails with kInvalidArgument when the value is not an int
// above 0.
std::expected<std::optional<base::quantity::SampleCount>, Error> Authored(
    const AuthoredSamples& authored, std::string_view path) {
  if (authored.authored == SamplesAuthored::kNo) {
    return std::nullopt;
  }
  if (authored.authored == SamplesAuthored::kOtherType || authored.value <= 0) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("{}: umbra:samplesPerPixel must be an int above 0", path)));
  }
  return base::quantity::SampleCount(
      static_cast<std::uint32_t>(authored.value));
}

// umbra:samplesPerPixel. It is the value `product` authors, on the prim at
// `product_path`. Else it is the value `settings` author, on the prim at
// `settings_path`. Else it is kDefaultSamplesPerPixel.
std::expected<base::quantity::SampleCount, Error> SamplesPerPixel(
    const AuthoredSamples& product, std::string_view product_path,
    const AuthoredSamples& settings, std::string_view settings_path) {
  const auto own = Authored(product, product_path);
  if (!own.has_value()) {
    return std::unexpected(own.error());
  }
  if (own->has_value()) {
    return **own;
  }
  return Authored(settings, settings_path)
      .transform([](std::optional<base::quantity::SampleCount> value) {
        return value.value_or(kDefaultSamplesPerPixel);
      });
}

// A product of `framing` for `file`, with no vars, its window found. Fails
// with kInvalidArgument, naming `owner`, when that window holds no pixel.
std::expected<RenderProduct, Error> Framed(std::string file,
                                           const SettingsFraming& framing,
                                           std::string_view owner) {
  RenderProduct product;
  product.file = std::move(file);
  product.resolution = framing.resolution;
  product.pixel_aspect_ratio = framing.pixel_aspect_ratio;
  product.aspect_ratio_conform_policy =
      ConformPolicyOf(framing.aspect_ratio_conform_policy);
  product.data_window_ndc = framing.data_window_ndc;
  product.window = PixelWindowOf(product.resolution, product.data_window_ndc);
  product.scene_window = product.window;
  product.motion_blur = framing.motion_blur;
  product.depth_of_field = framing.depth_of_field;
  // The camera model may squeeze the pixels. Until the render delegate
  // evaluates the camera, the file's ratio is the authored one.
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

// The vars that a product orders, sorted into those umbra renders and those
// it leaves out.
struct ProductVars {
  // In the product's order.
  std::vector<RenderVar> rendered;
  // In the product's order.
  std::vector<LeftOutVar> left_out;
};

// The vars of `product`, sorted into those umbra renders and those it does
// not.
ProductVars VarsOf(const ProductDescription& product) {
  ProductVars vars;
  for (const VarDescription& var : product.vars) {
    // A var without a sourceName is the quantity it is named after.
    const std::string source_name =
        var.source_name.empty() ? var.name : var.source_name;
    const auto source = SourceOf(var.source_type, source_name);
    if (!source.has_value()) {
      vars.left_out.push_back({.product = product.path, .what = source_name});
      continue;
    }
    const auto channels = VarChannels(*source, var.data_type);
    if (!channels.has_value()) {
      vars.left_out.push_back({
          .product = product.path,
          .what = std::format("{} as {}", source_name, var.data_type),
      });
      continue;
    }
    const bool named = RenderVarOf(*source).kind == RenderVarKind::kNamed;
    vars.rendered.push_back({
        .name = var.name,
        .source = *source,
        .source_name = named ? source_name : std::string(),
        .type =
            ChannelTypeOf(var.data_type_authored == DataTypeAuthored::kYes
                              ? std::optional<std::string_view>(var.data_type)
                              : std::nullopt),
        .channels = *channels,
    });
  }
  return vars;
}

// Checks that no var of `product`, which messages name `owner`, takes a name
// that umbra keeps for its own layers (IsReservedVarName). Fails with
// kInvalidArgument, naming the first that does.
std::expected<void, Error> CheckVarNames(const ProductDescription& product,
                                         std::string_view owner) {
  for (const VarDescription& var : product.vars) {
    if (IsReservedVarName(var.name)) {
      return std::unexpected(Error(
          ErrorCode::kInvalidArgument,
          std::format("{}: render var '{}' has a name that umbra keeps for the "
                      "layers that it adds, those that start with umbra and "
                      "an uppercase letter; rename it",
                      owner, var.name)));
    }
  }
  return {};
}

// The render product of `product` of `settings`, at the frame that `naming`
// gives. `vars` are the vars of `product` that umbra renders.
std::expected<RenderProduct, Error> Convert(const ProductDescription& product,
                                            std::vector<RenderVar> vars,
                                            const SettingsDescription& settings,
                                            const ProductNaming& naming) {
  const std::string owner = std::format("render product {}", product.path);
  if (auto named = CheckVarNames(product, owner); !named.has_value()) {
    return std::unexpected(named.error());
  }
  if (product.vars.empty()) {
    return std::unexpected(Error(ErrorCode::kInvalidArgument,
                                 std::format("{} has no orderedVars", owner)));
  }
  if (product.camera.empty()) {
    return std::unexpected(Error(ErrorCode::kInvalidArgument,
                                 std::format("{} has no camera", owner)));
  }
  if (vars.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("{} has no var umbra renders", owner)));
  }
  const auto samples =
      SamplesPerPixel(product.samples_per_pixel, product.path,
                      settings.samples_per_pixel, settings.path);
  if (!samples.has_value()) {
    return std::unexpected(samples.error());
  }
  auto framed = Framed(ExpandFrame(product.name, naming.time_code),
                       product.framing, owner);
  if (!framed.has_value()) {
    return std::unexpected(framed.error());
  }
  framed->path = product.path;
  framed->camera_prim = product.camera;
  framed->samples_per_pixel = *samples;
  framed->vars = std::move(vars);
  return framed;
}

// The implicit product of `settings`, which name no products, at the frame
// that `naming` gives.
std::expected<RenderProduct, Error> Implicit(
    const SettingsDescription& settings, const ProductNaming& naming) {
  const std::string owner = std::format("render settings {}", settings.path);
  if (settings.camera.empty()) {
    return std::unexpected(Error(ErrorCode::kInvalidArgument,
                                 std::format("{} have no camera", owner)));
  }
  const auto samples =
      SamplesPerPixel({}, {}, settings.samples_per_pixel, settings.path);
  if (!samples.has_value()) {
    return std::unexpected(samples.error());
  }
  auto framed = Framed(ImplicitProductFile(naming.scene, naming.time_code),
                       settings.framing, owner);
  if (!framed.has_value()) {
    return std::unexpected(framed.error());
  }
  framed->path = settings.path;
  framed->camera_prim = settings.camera;
  framed->samples_per_pixel = *samples;
  framed->vars.push_back({
      .name = "color",
      .source = RenderVarSource::kColor,
      .source_name = {},
      .type = ChannelType::kHalf,
      .channels = RenderVarOf(RenderVarSource::kColor).channels,
  });
  return framed;
}

// `converted`, the products of `settings`, with the windows that `crop` leaves
// them. Each product keeps the part of its data window that the crop covers
// too. A product left without a pixel goes, and its path joins outside_crop.
// With no crop, `converted` is as it is. Fails with kInvalidArgument, naming
// the crop and the settings' resolution, when no product is left.
std::expected<SettingsProducts, Error> Cropped(
    SettingsProducts converted, const SettingsDescription& settings,
    const std::optional<Crop>& crop) {
  if (!crop.has_value()) {
    return converted;
  }
  const std::array<float, 4> window =
      CropWindowNdc(*crop, settings.framing.resolution);
  std::vector<RenderProduct> kept;
  for (RenderProduct& product : converted.products) {
    product.data_window_ndc = IntersectWindows(product.data_window_ndc, window);
    product.window = PixelWindowOf(product.resolution, product.data_window_ndc);
    if (product.window.IsEmpty()) {
      converted.outside_crop.push_back(std::move(product.path));
      continue;
    }
    kept.push_back(std::move(product));
  }
  if (kept.empty()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("render settings {}: the crop {} holds no pixel of any "
                    "of their products, in their {}x{} image",
                    settings.path, CropText(*crop),
                    settings.framing.resolution.at(0),
                    settings.framing.resolution.at(1))));
  }
  converted.products = std::move(kept);
  return converted;
}

}  // namespace

std::expected<PathGuiding, Error> PathGuidingOf(const AuthoredGuiding& authored,
                                                std::string_view path) {
  switch (authored.authored) {
    case GuidingAuthored::kNo:
      return PathGuiding::kOff;
    case GuidingAuthored::kBool:
      return authored.value;
    case GuidingAuthored::kOtherType:
      break;
  }
  return std::unexpected(
      Error(ErrorCode::kInvalidArgument,
            std::format("{}: {} must be a bool", path, kPathGuidingName)));
}

AspectRatioConformPolicy ConformPolicyOf(std::string_view token) {
  using enum AspectRatioConformPolicy;
  if (token == "cropAperture") {
    return kCropAperture;
  }
  if (token == "adjustApertureWidth") {
    return kAdjustApertureWidth;
  }
  if (token == "adjustApertureHeight") {
    return kAdjustApertureHeight;
  }
  if (token == "adjustPixelAspectRatio") {
    return kAdjustPixelAspectRatio;
  }
  return kExpandAperture;
}

std::expected<SettingsProducts, Error> ProductsOf(
    const SettingsDescription& settings, const ProductNaming& naming,
    const std::optional<Crop>& crop) {
  SettingsProducts converted;
  if (settings.products.empty()) {
    auto implicit = Implicit(settings, naming);
    if (!implicit.has_value()) {
      return std::unexpected(implicit.error());
    }
    converted.products.push_back(std::move(*implicit));
    return Cropped(std::move(converted), settings, crop);
  }
  for (const ProductDescription& product : settings.products) {
    ProductVars vars = VarsOf(product);
    converted.left_out.insert(converted.left_out.end(),
                              std::make_move_iterator(vars.left_out.begin()),
                              std::make_move_iterator(vars.left_out.end()));
    auto one = Convert(product, std::move(vars.rendered), settings, naming);
    if (!one.has_value()) {
      return std::unexpected(one.error());
    }
    converted.products.push_back(std::move(*one));
  }
  return Cropped(std::move(converted), settings, crop);
}

std::expected<ImageTileOrder, base::core::Error> ImageTileOrderOf(
    const AuthoredText& authored, std::string_view settings_path) {
  if (authored.authored == TextAuthored::kNo) {
    return ImageTileOrder::kHilbert;
  }
  constexpr std::array kOrders{
      ImageTileOrder::kHilbert,
      ImageTileOrder::kScanline,
      ImageTileOrder::kSpiral,
  };
  const auto* const named =
      std::ranges::find_if(kOrders, [&authored](ImageTileOrder order) {
        return authored.text == ImageTileOrderLabel(order);
      });
  if (authored.authored == TextAuthored::kText && named != kOrders.end()) {
    return *named;
  }
  return std::unexpected(base::core::Error(
      base::core::ErrorCode::kInvalidArgument,
      std::format("render settings {}: {} must be hilbert, scanline or spiral",
                  settings_path, kImageTileOrderName)));
}

}  // namespace umbra::contract::product
