// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The color space that a scene gives a color or a texture in, as the render
// delegate reads it. Three numbers do not say which red, green and blue they
// count, and the color space does (include/umbra/base/bridge/ocio/ocio.h). The
// render delegate converts a color into ACEScg at once. The texels of a texture
// are not read here. It only gets the name of its color space in the OCIO
// config.

#pragma once

#include <pxr/base/tf/token.h>
#include <pxr/pxr.h>

#include <expected>
#include <span>
#include <string>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

// The color space of a USD color that authors none. It is scene-linear
// Rec.709, by its name in OpenColorIO's CG config. USD assumes it of an
// untagged color.
inline constexpr std::string_view kDefaultColorSpace = "lin_rec709_scene";

// Converts `rgb` in place into ACEScg, from the color space `color_space`.
// `rgb` holds RGB triples one after another. An empty `color_space` means
// kDefaultColorSpace. Fails as base::bridge::ocio::ConvertToAcescg does.
[[nodiscard]] std::expected<void, base::core::Error> ConvertColorToAcescg(
    const pxr::TfToken& color_space, std::span<float> rgb);

// Whether the texels of `file` are sRGB, by USD's convention. They are when the
// file's metadata says so. Without metadata, they are when the file is 8-bit
// with 3 or 4 channels. For a UDIM set, the first UDIM tile tells. Opens the
// file's header, so it is not cheap. False when the file does not open.
[[nodiscard]] bool IsSrgb(const std::string& file);

// The color space of the texels of the texture `file`, by its name in the
// OpenColorIO config. It is `authored`, or `fallback` when `authored` is
// empty. The name auto becomes sRGB or raw, as the file tells. Fails with
// the reason when the config has no such color space.
[[nodiscard]] std::expected<std::string, std::string> TextureColorSpace(
    const pxr::TfToken& authored, const std::string& file,
    std::string_view fallback);

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
