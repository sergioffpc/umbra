// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the umbra app names the channels of a render var's layer.
//
// 1. Pick the name set of the var's source: RGBA for the color-like
//    sources, Z for depth, and XYZW for every other (normal, primvar).
// 2. Keep its first names, as many as the var has channels: a normal's 3
//    channels give X, Y, Z, a 2-component primvar X, Y.

#include "channels.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "umbra/delegate/render_settings.h"

namespace umbra {

std::span<const std::string_view> ChannelNames(delegate::RenderVarSource source,
                                               std::uint32_t channels) {
  using delegate::RenderVarSource;
  static constexpr std::array<std::string_view, 4> kColor{"R", "G", "B", "A"};
  static constexpr std::array<std::string_view, 1> kDepth{"Z"};
  static constexpr std::array<std::string_view, 4> kVector{"X", "Y", "Z", "W"};
  // Sources without a case of their own below fall back to vector names.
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
  // A layer may have fewer channels than its set has names (normal: 3 of
  // XYZW); never more names than the set holds.
  return names.first(std::min<std::size_t>(channels, names.size()));
}

}  // namespace umbra
