// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render names the channels of a render var's layer.
//
// 1. ChannelNames picks the name set of the var's source. The color-like
//    sources take RGBA, depth takes Z, and every other source takes XYZW
//    (normal, primvar).
// 2. ChannelNames keeps the set's first names, one per channel of the var.
//    A normal's 3 channels give X, Y, Z. A primvar of 2 components gives
//    X, Y.

#include "umbra/render/channels.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "umbra/render/render_product.h"

namespace umbra::render {

std::span<const std::string_view> ChannelNames(RenderVarSource source,
                                               std::uint32_t channels) {
  static constexpr std::array<std::string_view, 4> kColor{"R", "G", "B", "A"};
  static constexpr std::array<std::string_view, 1> kDepth{"Z"};
  static constexpr std::array<std::string_view, 4> kVector{"X", "Y", "Z", "W"};
  // A source without a case of its own below takes the vector names.
  std::span<const std::string_view> names = kVector;
  switch (source) {
    case RenderVarSource::kColor:
    case RenderVarSource::kDenoisedColor:
    case RenderVarSource::kAlbedo:
    case RenderVarSource::kLpe:
      names = kColor;
      break;
    case RenderVarSource::kDepth:
      names = kDepth;
      break;
    case RenderVarSource::kNormal:
    case RenderVarSource::kPrimvar:
      break;
  }
  // A layer may have fewer channels than its set has names: a normal has 3
  // of XYZW. The result never holds more names than the set.
  return names.first(std::min<std::size_t>(channels, names.size()));
}

}  // namespace umbra::render
