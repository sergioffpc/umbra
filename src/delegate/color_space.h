// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The color space that a stage authors a color or a texture in, as the
// render delegate reads it. The render delegate converts a color into
// ACEScg. It gives a texture the name of its texels' color space in the
// OCIO config. include/umbra/ext/ocio/ocio.h explains color spaces.

#pragma once

#include <pxr/base/tf/token.h>
#include <pxr/pxr.h>

#include <expected>
#include <span>
#include <string>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// The color space of a USD color that authors none. It is scene-linear
// Rec.709, by its name in OpenColorIO's CG config. USD assumes it of an
// untagged color.
inline constexpr std::string_view kDefaultColorSpace = "lin_rec709_scene";

// Converts `rgb` in place into ACEScg, from the color space `color_space`.
// `rgb` holds RGB triples one after another. An empty `color_space` means
// kDefaultColorSpace. Fails as ext::ocio::ConvertToAcescg does.
[[nodiscard]] std::expected<void, core::Error> ConvertColorToAcescg(
    const pxr::TfToken& color_space, std::span<float> rgb);

// Whether the texels of `file` are sRGB, by USD's convention. They are when
// the file's metadata says so. Without metadata, they are when the file is
// 8-bit with 3 or 4 channels. For a UDIM set, the first tile tells. Opens
// the file's header, so it is not cheap. False when the file does not
// open.
[[nodiscard]] bool IsSrgb(const std::string& file);

// The color space of the texels of the texture `file`, by its name in the
// OpenColorIO config. It is `authored`, or `fallback` when `authored` is
// empty. The name auto becomes sRGB or raw, as the file tells. Fails with
// the reason when the config has no such color space.
[[nodiscard]] std::expected<std::string, std::string> TextureColorSpace(
    const pxr::TfToken& authored, const std::string& file,
    std::string_view fallback);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
