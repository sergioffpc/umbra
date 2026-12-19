// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node converts the products of the render settings. The
// coordinator node reads the settings with UsdRender, without Hydra. It
// describes the products to the render module, and places their files. The
// render module converts them by the rules the render delegate uses too
// (include/umbra/render/settings_products.h).
//
// 1. The coordinator node copies each value ext::usd reads into the render
//    description:
//    a. the framing's motion blur and depth of field, as the devices' enums;
//    b. umbra:samplesPerPixel, unchecked, with whether it is an int.
// 2. render::ProductsOf converts the description.
// 3. Each relative file resolves against the directory. Then the file is
//    prepared for writing.

#include "umbra/coordinator/products.h"

#include <cstdint>
#include <expected>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/device/image.h"
#include "umbra/ext/usd/settings_prim.h"
#include "umbra/render/outputs.h"
#include "umbra/render/render_product.h"
#include "umbra/render/settings_products.h"

namespace umbra::coordinator {
namespace {

using ::umbra::core::Error;
using ::umbra::render::RenderProduct;

// umbra:samplesPerPixel as a prim authors it, in the render module's type.
render::AuthoredSamples SamplesOf(
    const ext::usd::AuthoredValue<std::int32_t>& authored) {
  switch (authored.authored) {
    case ext::usd::Authored::kNo:
      return {};
    case ext::usd::Authored::kValue:
      return {
          .authored = render::SamplesAuthored::kInt,
          .value = authored.value,
      };
    case ext::usd::Authored::kOtherType:
      return {.authored = render::SamplesAuthored::kOtherType, .value = 0};
  }
  return {};
}

// `framing` in the render module's type. Its motion blur and depth of field
// become the devices' enums.
render::SettingsFraming FramingOf(const ext::usd::Framing& framing) {
  return {
      .resolution = framing.resolution,
      .pixel_aspect_ratio = framing.pixel_aspect_ratio,
      .aspect_ratio_conform_policy = framing.aspect_ratio_conform_policy,
      .data_window_ndc = framing.data_window_ndc,
      .motion_blur = framing.motion_blur == ext::usd::MotionBlur::kEnabled
                         ? device::MotionBlur::kEnabled
                         : device::MotionBlur::kDisabled,
      .depth_of_field =
          framing.depth_of_field == ext::usd::DepthOfField::kEnabled
              ? device::DepthOfField::kEnabled
              : device::DepthOfField::kDisabled,
  };
}

// `product` described to the render module, with its render vars in order.
render::ProductDescription DescriptionOf(
    const ext::usd::SettingsProduct& product) {
  render::ProductDescription description{
      .path = product.path,
      .name = product.name,
      .camera = product.camera,
      .framing = FramingOf(product.framing),
      .samples_per_pixel = SamplesOf(product.samples_per_pixel),
      .vars = {},
  };
  description.vars.reserve(product.vars.size());
  for (const ext::usd::SettingsVar& var : product.vars) {
    description.vars.push_back({
        .name = var.name,
        .source_type = var.source_type,
        .source_name = var.source_name,
        .data_type = var.data_type,
        .data_type_authored =
            var.data_type_authored == ext::usd::Authored::kValue
                ? render::DataTypeAuthored::kYes
                : render::DataTypeAuthored::kNo,
    });
  }
  return description;
}

// `settings` described to the render module, with its products in order.
render::SettingsDescription DescriptionOf(
    const ext::usd::SettingsPrim& settings) {
  render::SettingsDescription description{
      .path = settings.path,
      .camera = settings.camera,
      .framing = FramingOf(settings.framing),
      .samples_per_pixel = SamplesOf(settings.samples_per_pixel),
      .products = {},
  };
  description.products.reserve(settings.products.size());
  for (const ext::usd::SettingsProduct& product : settings.products) {
    description.products.push_back(DescriptionOf(product));
  }
  return description;
}

}  // namespace

std::expected<std::vector<RenderProduct>, Error> ProductsOf(
    const ext::usd::SettingsPrim& settings, const ProductPlace& place) {
  auto converted =
      render::ProductsOf(DescriptionOf(settings),
                         {.scene = place.scene, .time_code = place.time_code});
  if (!converted.has_value()) {
    return std::unexpected(converted.error());
  }
  for (RenderProduct& product : converted->products) {
    product.file = render::InDirectory(place.directory, product.file);
    if (auto prepared = render::PrepareOutput(product.file);
        !prepared.has_value()) {
      return std::unexpected(prepared.error());
    }
  }
  return std::move(converted->products);
}

}  // namespace umbra::coordinator
