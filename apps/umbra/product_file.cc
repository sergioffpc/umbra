// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the umbra app writes a render product.
//
// 1. Make one OpenEXR layer per render var, in the product's order, viewing
//    the var's pixels in place: no copy is made.
// 2. Convert the camera's Imath matrices to the row-major float arrays the
//    file's worldToCamera and worldToNDC attributes hold.
// 3. Hand the image to OpenImageIO through umbra::ext::oiio::WriteExr,
//    which writes a .tmp file beside it and then replaces the file, so a
//    failed write leaves the previous file as it was.

#include "product_file.h"

#include <expected>
#include <format>
#include <optional>
#include <string>
#include <vector>

#include "channels.h"
#include "umbra/core/error.h"
#include "umbra/core/version.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/delegate/session.h"
#include "umbra/device/transforms.h"
#include "umbra/ext/oiio/oiio.h"

namespace umbra {

std::expected<ext::oiio::ExrWritten, core::Error> WriteProduct(
    const delegate::RenderedProduct& rendered, std::optional<double> frame) {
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
  });
}

}  // namespace umbra
