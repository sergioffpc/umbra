// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node converts the products of the render settings. The
// coordinator node reads the settings with UsdRender, without Hydra. It
// describes the products to the product module, and places their files. The
// product module converts them by the rules the render delegate uses too
// (include/umbra/contract/product/settings_products.h).
//
// 1. The coordinator node copies each value the OpenUSD bridge reads into the
// render
//    description:
//    a. the framing's motion blur and depth of field, as the devices' enums;
//    b. umbra:samplesPerPixel, unchecked, with whether it is an int.
// 2. contract::product::ProductsOf converts the description.
// 3. Each relative file resolves against the directory. Then the file is
//    prepared for writing.

#include "umbra/coordinator/run/products.h"

#include <cstdint>
#include <expected>
#include <utility>
#include <vector>

#include "umbra/base/bridge/usd/settings_prim.h"
#include "umbra/base/core/error.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/outputs.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/product/settings_products.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::core::Error;
using ::umbra::contract::product::RenderProduct;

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

std::expected<std::vector<RenderProduct>, Error> ProductsOf(
    const base::bridge::usd::SettingsPrim& settings,
    const ProductPlace& place) {
  auto converted = contract::product::ProductsOf(
      DescriptionOf(settings),
      {.scene = place.scene, .time_code = place.time_code});
  if (!converted.has_value()) {
    return std::unexpected(converted.error());
  }
  for (RenderProduct& product : converted->products) {
    product.file =
        contract::product::InDirectory(place.directory, product.file);
    if (auto prepared = contract::product::PrepareOutput(product.file);
        !prepared.has_value()) {
      return std::unexpected(prepared.error());
    }
  }
  return std::move(converted->products);
}

}  // namespace umbra::coordinator::run
