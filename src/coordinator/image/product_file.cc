// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render writes a render product.
//
// 1. WriteProduct makes one OpenEXR layer per render var, in the product's
//    order. Each layer views the var's pixels in place, with no copy.
// 2. It converts the camera's transform and projection to the row-major
//    float arrays of the file's worldToCamera and worldToNDC attributes.
// 3. It records what the colors mean: ACEScg's chromaticities. So a viewer
//    or a compositor needs no one to say it.
// 4. It gives the file the stage's time codes per second as its frame rate,
//    an exact fraction. It does so whenever the file has a time code and
//    FrameRateOf finds a rate. So a sequence of files tells how fast it
//    plays.
// 5. It hands the image to OpenImageIO through
//    umbra::base::bridge::oiio::WriteExr. WriteExr writes a .tmp file beside
//    the file, then replaces the file. So a failed write leaves the previous
//    file as it was.

#include "umbra/coordinator/image/product_file.h"

#include <expected>
#include <format>
#include <optional>
#include <string>
#include <vector>

#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/version.h"
#include "umbra/base/math/projection.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/image/channels.h"
#include "umbra/coordinator/image/frame_rate.h"

namespace umbra::coordinator::image {
namespace {

// The stage's `time_codes_per_second` as the file's framesPerSecond. None
// when it is no rate (see FrameRateOf).
std::optional<base::bridge::oiio::ExrRational> RationalOf(
    base::quantity::TimeCodesPerSecond time_codes_per_second) {
  return FrameRateOf(time_codes_per_second).transform([](FrameRate rate) {
    return base::bridge::oiio::ExrRational{
        .numerator = rate.frames,
        .denominator = rate.seconds,
    };
  });
}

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
  const std::string software = std::format("umbra {}", base::core::Version());
  // The data window is the product's pixel window. Its origin is in pixels
  // of the display window, which is the resolution.
  return base::bridge::oiio::WriteExr({
      .file = product.file,
      .resolution = product.resolution,
      .data_origin = {product.window.x_min, product.window.y_min},
      .data_size = {product.window.width(), product.window.height()},
      .layers = layers,
      .world_to_camera = base::math::RowMajor<float>(product.world_to_camera),
      .world_to_ndc = base::math::RowMajor<float>(product.world_to_ndc),
      .pixel_aspect_ratio = product.file_pixel_aspect_ratio,
      .chromaticities = base::colorimetry::kAcescgChromaticities,
      .software = software,
      .time_code = time_code,
      .frames_per_second = time_code.has_value()
                               ? RationalOf(time_codes_per_second)
                               : std::nullopt,
  });
}

}  // namespace umbra::coordinator::image
