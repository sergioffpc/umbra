// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The color space a stage authors a color or a texture in, as the
// delegate reads it: a color converted into ACEScg, a texture given the
// name of its texels' color space in the OCIO config. Color spaces are
// explained in include/umbra/ext/ocio/ocio.h.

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

// The color space of a USD color that authors none: scene-linear Rec.709,
// by its name in OpenColorIO's CG config, as USD assumes of an untagged
// color.
inline constexpr std::string_view kDefaultColorSpace = "lin_rec709_scene";

// Converts `rgb`, RGB triples one after another, in place into ACEScg from
// the color space `color_space`, kDefaultColorSpace when empty. Fails as
// ext::ocio::ConvertToAcescg does.
[[nodiscard]] std::expected<void, core::Error> ConvertColorToAcescg(
    const pxr::TfToken& color_space, std::span<float> rgb);

// Whether the texels of `file` are sRGB, by USD's convention: as its
// metadata says, or else when it is 8-bit with 3 or 4 channels. The first
// tile of a UDIM set tells. Opens the file's header, so it is not cheap;
// false when the file does not open.
[[nodiscard]] bool IsSrgb(const std::string& file);

// The color space of the texels of the texture `file`, by its name in the
// OpenColorIO config: `authored`, else `fallback`. auto becomes sRGB or
// raw, as the file tells. Fails with why when the config has no such color
// space.
[[nodiscard]] std::expected<std::string, std::string> TextureColorSpace(
    const pxr::TfToken& authored, const std::string& file,
    std::string_view fallback);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
