// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the umbra app writes a render product.
//
// 1. Make one OpenEXR layer per render var, in the product's order, viewing
//    the var's pixels in place: no copy is made. OpenEXR stores them sorted
//    by name.
// 2. Convert the camera's Imath matrices to the row-major float arrays the
//    file's worldToCamera and worldToNDC attributes hold.
// 3. Give the file the stage's time codes per second as its frame rate,
//    an exact fraction, whenever it has a frame, so that a sequence of
//    files tells how fast it plays.
// 4. Hand the image to OpenImageIO through umbra::ext::oiio::WriteExr,
//    which writes a .tmp file beside it and then replaces the file, so a
//    failed write leaves the previous file as it was.

#include "product_file.h"

#include <expected>
#include <format>
#include <optional>
#include <string>
#include <vector>

#include "channels.h"
#include "frames.h"
#include "umbra/core/error.h"
#include "umbra/core/version.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/delegate/session.h"
#include "umbra/device/transforms.h"
#include "umbra/ext/oiio/oiio.h"

namespace umbra {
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
    const delegate::RenderedProduct& rendered, std::optional<double> frame,
    double time_codes_per_second) {
  using ext::oiio::ChannelFormat;
  const delegate::RenderProduct& product = *rendered.product;
  std::vector<ext::oiio::ExrLayer> layers;
  layers.reserve(rendered.vars.size());
  for (const delegate::RenderedVar& var : rendered.vars) {
    layers.push_back({
        .name = var.var->name,
        .channels = ChannelNames(var.var->source, var.var->channels),
        .format = var.var->type == delegate::ChannelType::kHalf
                      ? ChannelFormat::kHalf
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
      .world_to_camera = device::RowMajor<float>(product.world_to_camera),
      .world_to_ndc = device::RowMajor<float>(product.world_to_ndc),
      .pixel_aspect_ratio = product.file_pixel_aspect_ratio,
      .software = software,
      .frame = frame,
      .frames_per_second =
          frame.has_value() ? RationalOf(time_codes_per_second) : std::nullopt,
  });
}

}  // namespace umbra
