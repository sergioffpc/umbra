// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A texture: a file that materials and lights read, with the color space
// of its texels.
//
// Read it in the units and conventions of render data. See
// include/umbra/contract/prim/render_data.h.

#pragma once

#include <string_view>
#include <tuple>

#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/prim_id.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::prim {

// A texture that materials and lights read. The renderer converts its
// texels to ACEScg as it reads them.
struct Texture {
  // The texture's id among the textures.
  TextureId id{};
  // The absolute path of the texture's file. A UDIM set keeps its "<UDIM>"
  // token ("/show/tex/body.<UDIM>.exr").
  std::string_view file;
  // The color space of the texels, by its name in the OpenColorIO config
  // ("sRGB Encoded Rec.709 (sRGB)", "Raw").
  std::string_view color_space;
};

// The members of a texture, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const Texture& texture) {
  const auto& [id, file, color_space] = texture;
  return std::tie(id, file, color_space);
}

}  // namespace umbra::contract::prim

UMBRA_ASSUME_NONNULL_END
