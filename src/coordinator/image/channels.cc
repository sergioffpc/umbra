// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the names of a render var's channels are chosen.
//
// 1. The var's source, what the var holds, picks a set of names: R, G, B, A for
//    colors, Z for the depth, and X, Y, Z, W for the rest.
// 2. The var takes the first names of the set, one per channel. A normal has 3
//    channels, so it takes X, Y and Z. A primvar of 2 numbers takes X and Y.

#include "umbra/coordinator/image/channels.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <string_view>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/render_product.h"

namespace umbra::coordinator::image {

std::span<const std::string_view> ChannelNames(
    contract::product::RenderVarSource source,
    base::quantity::ChannelCount channels) {
  static constexpr std::array<std::string_view, 4> kColor{"R", "G", "B", "A"};
  static constexpr std::array<std::string_view, 1> kDepth{"Z"};
  static constexpr std::array<std::string_view, 4> kVector{"X", "Y", "Z", "W"};
  // A source without a case of its own below takes the vector names.
  std::span<const std::string_view> names = kVector;
  switch (source) {
    case contract::product::RenderVarSource::kColor:
    case contract::product::RenderVarSource::kDenoisedColor:
    case contract::product::RenderVarSource::kAlbedo:
    case contract::product::RenderVarSource::kLpe:
      names = kColor;
      break;
    case contract::product::RenderVarSource::kDepth:
      names = kDepth;
      break;
    case contract::product::RenderVarSource::kNormal:
    case contract::product::RenderVarSource::kGuiding:
    case contract::product::RenderVarSource::kPrimvar:
      break;
  }
  // A var may have fewer channels than its set has names: a normal has 3, of
  // the 4 names XYZW. The result never holds more names than the set.
  return names.first(std::min<std::size_t>(channels.Value(), names.size()));
}

}  // namespace umbra::coordinator::image
