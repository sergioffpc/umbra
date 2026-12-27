// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render product becomes its OpenEXR file.
// include/umbra/coordinator/image/product_file.h says what the file holds.
//
// 1. Each render var becomes a layer, in the product's order. A layer only
//    points at the var's pixels, and copies none.
// 2. The camera's two matrices are written out row by row, as 16 floats each.
// 3. The chromaticities of ACEScg go in, which say what the colors mean.
// 4. FrameRateOf turns the stage's time codes per second into a fraction. A
//    file without a time code gets no rate, since it is no part of a sequence.
//    A rate that FrameRateOf cannot turn into a fraction is left out too.
// 5. umbra::base::bridge::oiio::WriteExr writes it all to a temporary file, and
//    renames it over the product's file. It returns once the disk has the
//    image.

#include "umbra/coordinator/image/product_file.h"

#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/version.h"
#include "umbra/base/math/projection.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/image/channels.h"
#include "umbra/coordinator/image/frame_rate.h"

namespace umbra::coordinator::image {
namespace {

// The attribute that says how many passes an image holds.
constexpr std::string_view kPassesAttribute = "umbra:passes";

}  // namespace

std::expected<base::bridge::oiio::ExrWritten, base::core::Error> WriteProduct(
    const contract::product::RenderedProduct& rendered,
    std::optional<base::quantity::TimeCode> time_code,
    base::quantity::TimeCodesPerSecond time_codes_per_second) {
  using base::bridge::oiio::ChannelFormat;
  const contract::product::RenderProduct& product = *rendered.product;
  std::vector<base::bridge::oiio::ExrLayer> layers;
  layers.reserve(rendered.vars.size());
  for (const contract::product::RenderedVar& var : rendered.vars) {
    layers.push_back({
        .name = var.var->name,
        .channels = ChannelNames(var.var->source, var.var->channels),
        .format = var.var->type == contract::product::ChannelType::kHalf
                      ? ChannelFormat::kHalf
                      : ChannelFormat::kFloat,
        .pixels = var.pixels,
    });
  }
  const base::bridge::oiio::ExrAttribute passes{
      .name = kPassesAttribute,
      .value = static_cast<std::int32_t>(rendered.passes.Value()),
  };
  const std::array attributes{passes};
  const std::string software = std::format("umbra {}", base::core::Version());
  // The display window is the resolution. The data window is the product's
  // pixel window, and its origin is counted from the display window's top left.
  return base::bridge::oiio::WriteExr({
      .file = product.file,
      .resolution = product.resolution,
      .data_origin = {product.window.first.x(), product.window.first.y()},
      .data_size = {product.window.width(), product.window.height()},
      .layers = layers,
      .world_to_camera = base::math::RowMajor<float>(product.world_to_camera),
      .world_to_ndc = base::math::RowMajor<float>(product.world_to_ndc),
      .pixel_aspect_ratio = product.file_pixel_aspect_ratio,
      .chromaticities = base::colorimetry::kAcescgChromaticities,
      .software = software,
      .time_code = time_code,
      .frames_per_second = time_code.has_value()
                               ? FrameRateOf(time_codes_per_second)
                               : std::nullopt,
      .attributes = attributes,
  });
}

std::optional<base::quantity::PassCount> PassesInFile(std::string_view file) {
  const auto header = base::bridge::oiio::ReadFirstPartHeader(file);
  if (!header.has_value()) {
    return std::nullopt;
  }
  for (const base::bridge::oiio::ExrReadAttribute& attribute :
       header->attributes) {
    const std::int32_t* const passes =
        std::get_if<std::int32_t>(&attribute.value);
    if (attribute.name == kPassesAttribute && passes != nullptr &&
        *passes >= 0) {
      return base::quantity::PassCount(static_cast<std::uint32_t>(*passes));
    }
  }
  return std::nullopt;
}

}  // namespace umbra::coordinator::image
