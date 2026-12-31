// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the render delegate reads the color space of a color or a texture.
// src/render/frontend/delegate/color_space.h says what it reads.

#include "color_space.h"

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hio/image.h>
#include <pxr/usd/usdShade/udimUtils.h>

#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "umbra/base/bridge/ocio/ocio.h"
#include "umbra/base/core/error.h"

namespace umbra::render::frontend::delegate {
namespace {

using ::umbra::base::core::Error;

// The first file of `file`. For a UDIM set, it is the first UDIM tile. A UDIM
// set is a path with <UDIM> in it, which stands for 1001, 1002, and so on.
// Otherwise it is the file itself. It is none when a UDIM set has no UDIM tile.
std::optional<std::string> FirstFile(const std::string& file) {
  if (!pxr::UsdShadeUdimUtils::IsUdimIdentifier(file)) {
    return file;
  }
  const auto tiles =
      pxr::UsdShadeUdimUtils::ResolveUdimTilePaths(file, pxr::SdfLayerHandle());
  if (tiles.empty()) {
    return std::nullopt;
  }
  return tiles.front().first;
}

}  // namespace

bool IsSrgb(const std::string& file) {
  const std::optional<std::string> first = FirstFile(file);
  if (!first.has_value()) {
    return false;
  }
  // Hio applies USD's convention when the file's metadata does not say.
  const pxr::HioImageSharedPtr image = pxr::HioImage::OpenForReading(*first);
  return image != nullptr && image->IsColorSpaceSRGB();
}

std::expected<std::string, std::string> TextureColorSpace(
    const pxr::TfToken& authored, const std::string& file,
    std::string_view fallback) {
  std::string name =
      authored.IsEmpty() ? std::string(fallback) : authored.GetString();
  if (name == "auto") {
    name = IsSrgb(file) ? "sRGB" : "raw";
  }
  // UsdUVTexture's sourceColorSpace names sRGB as no config does. So the
  // name changes to the config's.
  if (name == "sRGB") {
    name = "srgb_texture";
  }
  return base::bridge::ocio::ColorSpaceName(name).transform_error(
      [](const Error& error) { return std::string(error.message()); });
}

std::expected<void, Error> ConvertColorToAcescg(const pxr::TfToken& color_space,
                                                std::span<float> rgb) {
  return base::bridge::ocio::ConvertToAcescg(
      color_space.IsEmpty() ? kDefaultColorSpace : color_space.GetString(),
      rgb);
}

}  // namespace umbra::render::frontend::delegate
