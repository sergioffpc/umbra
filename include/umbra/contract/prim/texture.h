// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A texture: an image file that a material or a light takes its color from,
// such as a photograph of wood.
//
// The problem. The numbers in an image file do not say what color they mean.
// The same 0.5 is one gray in a photograph from the web, and another in a
// render. So whoever reads the pixels also has to know their color space
// (include/umbra/base/bridge/ocio/ocio.h).
//
// The solution. The host names the file and the color space together, and gives
// the pair an id. Materials and lights refer to it by that id. Two of them that
// read the same file in the same color space share one texture.
//
// The devices receive the name of the file, and none of its pixels. No device
// reads the file. A surface whose color comes from a texture is rendered in a
// gray (include/umbra/render/backend/material/base_color.h), and a light with a
// texture emits its color evenly
// (include/umbra/render/backend/light/emitter.h).

#pragma once

#include <string_view>
#include <tuple>

#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/prim_id.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::prim {

// A texture: which file, and what its numbers mean. The pixels of a texture are
// called texels.
struct Texture {
  // The texture's id among the textures.
  TextureId id{};
  // The absolute path of the texture's file. A large texture may be split over
  // several files, a UDIM set, whose names differ in a number. The path then
  // has "<UDIM>" in place of the number ("/show/tex/body.<UDIM>.exr").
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
