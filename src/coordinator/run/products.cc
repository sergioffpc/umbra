// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node turns the render settings into products.
// include/umbra/coordinator/run/products.h says why it does.
//
// 1. Describe what the USD bridge read, in the types of the rules
//    (SettingsDescription). Nothing is judged here. A value of
//    umbra:samplesPerPixel that is no int is passed on as such, and the rules
//    refuse it.
// 2. Let the rules convert the description (contract::product::ProductsOf).
// 3. Check that each file stays in the run directory. `umbra render` checks the
//    names at the scene's default time. A productName may change from frame to
//    frame, so each frame is checked here too.
// 4. Take each file name from the run directory, and prepare the file for
//    writing.
//
// DenoiseWarnings goes over the products of every frame, and keeps the path of
// each product that it has seen, so that each warns once.

#include "umbra/coordinator/run/products.h"

#include <algorithm>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/bridge/usd/settings_prim.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/crop.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/product/outputs.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/product/settings_products.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::core::Error;
using ::umbra::contract::product::RenderProduct;
using ::umbra::contract::product::RenderVarSource;

// Whether `product` has a var of `source`.
bool HasVar(const RenderProduct& product, RenderVarSource source) {
  return std::ranges::contains(product.vars, source,
                               &contract::product::RenderVar::source);
}

// What `product` lacks of the layers that umbra denoise reads beside its color:
// "the albedo", "the normal", "the albedo and the normal", or empty for
// nothing.
std::string DenoiseLacks(const RenderProduct& product) {
  const bool albedo = HasVar(product, RenderVarSource::kAlbedo);
  const bool normal = HasVar(product, RenderVarSource::kNormal);
  if (albedo && normal) {
    return {};
  }
  if (!albedo && !normal) {
    return "the albedo and the normal";
  }
  return albedo ? "the normal" : "the albedo";
}

// The warning of `product`, which umbra denoise cannot denoise since it lacks
// `lacks`. The implicit product has `settings` as its path.
std::string DenoiseWarningOf(const RenderProduct& product,
                             std::string_view settings,
                             std::string_view lacks) {
  const std::string who =
      product.path == settings
          ? std::format("the implicit product of render settings {}",
                        product.path)
          : std::format("render product {}", product.path);
  return std::format("{} lacks {}, so umbra denoise cannot denoise it", who,
                     lacks);
}

// umbra:samplesPerPixel as a prim authors it, in the product module's type.
contract::product::AuthoredSamples SamplesOf(
    const base::bridge::usd::AuthoredValue<std::int32_t>& authored) {
  switch (authored.authored) {
    case base::bridge::usd::Authored::kNo:
      return {};
    case base::bridge::usd::Authored::kValue:
      return {
          .authored = contract::product::SamplesAuthored::kInt,
          .value = authored.value,
      };
    case base::bridge::usd::Authored::kOtherType:
      return {
          .authored = contract::product::SamplesAuthored::kOtherType,
          .value = 0,
      };
  }
  return {};
}

// `framing` in the product module's type. Its motion blur and depth of field
// become the devices' enums.
contract::product::SettingsFraming FramingOf(
    const base::bridge::usd::Framing& framing) {
  return {
      .resolution = framing.resolution,
      .pixel_aspect_ratio = framing.pixel_aspect_ratio,
      .aspect_ratio_conform_policy = framing.aspect_ratio_conform_policy,
      .data_window_ndc = framing.data_window_ndc,
      .motion_blur =
          framing.motion_blur == base::bridge::usd::MotionBlur::kEnabled
              ? contract::product::MotionBlur::kEnabled
              : contract::product::MotionBlur::kDisabled,
      .depth_of_field =
          framing.depth_of_field == base::bridge::usd::DepthOfField::kEnabled
              ? contract::product::DepthOfField::kEnabled
              : contract::product::DepthOfField::kDisabled,
  };
}

// `product` described to the product module, with its render vars in order.
contract::product::ProductDescription DescriptionOf(
    const base::bridge::usd::SettingsProduct& product) {
  contract::product::ProductDescription description{
      .path = product.path,
      .name = product.name,
      .camera = product.camera,
      .framing = FramingOf(product.framing),
      .samples_per_pixel = SamplesOf(product.samples_per_pixel),
      .vars = {},
  };
  description.vars.reserve(product.vars.size());
  for (const base::bridge::usd::SettingsVar& var : product.vars) {
    description.vars.push_back({
        .name = var.name,
        .source_type = var.source_type,
        .source_name = var.source_name,
        .data_type = var.data_type,
        .data_type_authored =
            var.data_type_authored == base::bridge::usd::Authored::kValue
                ? contract::product::DataTypeAuthored::kYes
                : contract::product::DataTypeAuthored::kNo,
    });
  }
  return description;
}

// `settings` described to the product module, with its products in order.
contract::product::SettingsDescription DescriptionOf(
    const base::bridge::usd::SettingsPrim& settings) {
  contract::product::SettingsDescription description{
      .path = settings.path,
      .camera = settings.camera,
      .framing = FramingOf(settings.framing),
      .samples_per_pixel = SamplesOf(settings.samples_per_pixel),
      .products = {},
  };
  description.products.reserve(settings.products.size());
  for (const base::bridge::usd::SettingsProduct& product : settings.products) {
    description.products.push_back(DescriptionOf(product));
  }
  return description;
}

}  // namespace

std::expected<contract::product::SettingsProducts, Error> ProductsOf(
    const base::bridge::usd::SettingsPrim& settings,
    const ProductPlace& place) {
  auto converted = contract::product::ProductsOf(
      DescriptionOf(settings),
      {.scene = place.scene, .time_code = place.time_code}, place.crop);
  if (!converted.has_value()) {
    return std::unexpected(converted.error());
  }
  for (RenderProduct& product : converted->products) {
    if (auto inside =
            contract::product::CheckInRunDirectory(product.path, product.file);
        !inside.has_value()) {
      return std::unexpected(inside.error());
    }
    product.file =
        contract::product::InDirectory(place.directory, product.file);
    if (auto prepared = contract::product::PrepareOutput(product.file);
        !prepared.has_value()) {
      return std::unexpected(prepared.error());
    }
  }
  return converted;
}

std::expected<void, Error> CheckCrop(
    const base::bridge::usd::SettingsPrim& settings, std::string_view scene,
    std::optional<base::quantity::TimeCode> time_code,
    const contract::product::Crop& crop) {
  return contract::product::ProductsOf(DescriptionOf(settings),
                                       {.scene = scene, .time_code = time_code},
                                       crop)
      .transform([](const contract::product::SettingsProducts&) {});
}

std::vector<std::string> DenoiseWarnings(
    std::span<const std::vector<RenderProduct>> frames,
    std::string_view settings) {
  std::vector<std::string> seen;
  std::vector<std::string> warnings;
  for (const std::vector<RenderProduct>& products : frames) {
    for (const RenderProduct& product : products) {
      if (std::ranges::contains(seen, product.path)) {
        continue;
      }
      seen.push_back(product.path);
      const std::string lacks = DenoiseLacks(product);
      if (HasVar(product, RenderVarSource::kColor) && !lacks.empty()) {
        warnings.push_back(DenoiseWarningOf(product, settings, lacks));
      }
    }
  }
  return warnings;
}

std::expected<contract::product::PathGuiding, Error> PathGuidingOf(
    const base::bridge::usd::SettingsPrim& settings) {
  contract::product::AuthoredGuiding authored;
  switch (settings.path_guiding.authored) {
    case base::bridge::usd::Authored::kNo:
      break;
    case base::bridge::usd::Authored::kValue:
      authored = {
          .authored = contract::product::GuidingAuthored::kBool,
          .value = settings.path_guiding.value == base::bridge::usd::Toggle::kOn
                       ? contract::product::PathGuiding::kOn
                       : contract::product::PathGuiding::kOff,
      };
      break;
    case base::bridge::usd::Authored::kOtherType:
      authored.authored = contract::product::GuidingAuthored::kOtherType;
      break;
  }
  return contract::product::PathGuidingOf(authored, settings.path);
}

std::expected<contract::product::ImageTileOrder, Error> ImageTileOrderOf(
    const base::bridge::usd::SettingsPrim& settings) {
  contract::product::AuthoredText authored;
  switch (settings.image_tile_order.authored) {
    case base::bridge::usd::Authored::kNo:
      break;
    case base::bridge::usd::Authored::kValue:
      authored = {
          .authored = contract::product::TextAuthored::kText,
          .text = settings.image_tile_order.value,
      };
      break;
    case base::bridge::usd::Authored::kOtherType:
      authored = {
          .authored = contract::product::TextAuthored::kOtherType,
          .text = {},
      };
      break;
  }
  return contract::product::ImageTileOrderOf(authored, settings.path);
}

}  // namespace umbra::coordinator::run
