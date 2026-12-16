// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render writes a render product.
//
// 1. Make one OpenEXR layer per render var, in the product's order, viewing
//    the var's pixels in place: no copy is made.
// 2. Convert the camera's transform and projection to the row-major float
//    arrays the file's worldToCamera and worldToNDC attributes hold.
// 3. Tell what its colors mean, ACEScg's chromaticities, so that a viewer or
//    a compositor needs no one to say it.
// 4. Give the file the stage's time codes per second as its frame rate,
//    an exact fraction, whenever it has a time code and FrameRateOf finds
//    one, so that a sequence of files tells how fast it plays.
// 5. Hand the image to OpenImageIO through umbra::ext::oiio::WriteExr,
//    which writes a .tmp file beside it and then replaces the file, so a
//    failed write leaves the previous file as it was.

#include "umbra/render/product_file.h"

#include <expected>
#include <format>
#include <optional>
#include <string>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/version.h"
#include "umbra/device/colorimetry.h"
#include "umbra/ext/oiio/oiio.h"
#include "umbra/math/projection.h"
#include "umbra/math/transform.h"
#include "umbra/render/channels.h"
#include "umbra/render/frame_rate.h"
#include "umbra/render/render_product.h"

namespace umbra::render {
namespace {

// The stage's `time_codes_per_second` as the file's framesPerSecond, or none
// when it is no rate (see FrameRateOf).
std::optional<ext::oiio::ExrRational> RationalOf(double time_codes_per_second) {
  return FrameRateOf(time_codes_per_second).transform([](FrameRate rate) {
    return ext::oiio::ExrRational{
        .numerator = rate.frames,
        .denominator = rate.seconds,
    };
  });
}

}  // namespace

std::expected<ext::oiio::ExrWritten, core::Error> WriteProduct(
    const RenderedProduct& rendered, std::optional<double> time_code,
    double time_codes_per_second) {
  using ext::oiio::ChannelFormat;
  const RenderProduct& product = *rendered.product;
  std::vector<ext::oiio::ExrLayer> layers;
  layers.reserve(rendered.vars.size());
  for (const RenderedVar& var : rendered.vars) {
    layers.push_back({
        .name = var.var->name,
        .channels = ChannelNames(var.var->source, var.var->channels),
        .format = var.var->type == ChannelType::kHalf ? ChannelFormat::kHalf
                                                      : ChannelFormat::kFloat,
        .pixels = var.pixels,
    });
  }
  const std::string software = std::format("umbra {}", core::Version());
  // The data window is the product's pixel window, its origin in pixels of
  // the display window, which is the resolution.
  return ext::oiio::WriteExr({
      .file = product.file,
      .resolution = product.resolution,
      .data_origin = {product.window.x_min, product.window.y_min},
      .data_size = {product.window.width(), product.window.height()},
      .layers = layers,
      .world_to_camera = math::RowMajor<float>(product.world_to_camera),
      .world_to_ndc = math::RowMajor<float>(product.world_to_ndc),
      .pixel_aspect_ratio = product.file_pixel_aspect_ratio,
      .chromaticities = device::kAcescgChromaticities,
      .software = software,
      .time_code = time_code,
      .frames_per_second = time_code.has_value()
                               ? RationalOf(time_codes_per_second)
                               : std::nullopt,
  });
}

}  // namespace umbra::render
