// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a RenderVar prim's sourceType, sourceName and dataType become the
// quantity, the channels and the channel type umbra renders it with. What
// each quantity is, and the table this reads, is in
// include/umbra/render/render_vars.h.

#include "umbra/render/render_vars.h"

#include <cctype>
#include <cstdint>
#include <optional>
#include <string_view>

#include "umbra/render/render_product.h"

namespace umbra::render {
namespace {

// The largest trailing count of a USD value type: the 4 of float4, or of
// matrix4d, whose count is its side.
constexpr std::uint32_t kMaxTypeCount = 4;

// The components of a quaternion (quatf, quath, quatd): a real part and an
// imaginary vector of 3, though its type name carries no count.
constexpr std::uint32_t kQuatComponents = 4;

}  // namespace

std::optional<RenderVarSource> SourceOf(std::string_view source_type,
                                        std::string_view source_name) {
  if (source_type == "lpe") {
    return RenderVarSource::kLpe;
  }
  if (source_type == "primvar") {
    return RenderVarSource::kPrimvar;
  }
  if (source_type == "raw") {
    return RawSource(source_name);
  }
  return std::nullopt;
}

std::uint32_t ComponentsOf(std::string_view data_type) {
  if (data_type.starts_with("quat")) {
    return kQuatComponents;
  }
  std::string_view name = data_type;
  // Strip the letters of a precision suffix ("f", "h", "d") that follow
  // the count, so that the count is the last character.
  while (!name.empty() &&
         std::isalpha(static_cast<unsigned char>(name.back())) != 0 &&
         name.size() > 1 &&
         std::isdigit(static_cast<unsigned char>(name.at(name.size() - 2))) !=
             0) {
    name.remove_suffix(1);
  }
  if (name.empty() ||
      std::isdigit(static_cast<unsigned char>(name.back())) == 0) {
    return 1;
  }
  const auto count = static_cast<std::uint32_t>(name.back() - '0');
  if (count < 1 || count > kMaxTypeCount) {
    return 1;
  }
  // A matrix's count is the size of its side: an N×N matrix, or a frame
  // (a 4×4 transform), holds N² values.
  const bool square = name.starts_with("matrix") || name.starts_with("frame");
  return square ? count * count : count;
}

std::optional<std::uint32_t> VarChannels(RenderVarSource source,
                                         std::string_view data_type) {
  const std::uint32_t fixed = RenderVarOf(source).channels;
  const std::uint32_t channels = fixed != 0 ? fixed : ComponentsOf(data_type);
  if (channels > kMaxChannels) {
    return std::nullopt;
  }
  return channels;
}

ChannelType ChannelTypeOf(std::optional<std::string_view> authored) {
  if (!authored.has_value()) {
    return ChannelType::kHalf;
  }
  const bool half = authored->starts_with("half") || authored->ends_with('h');
  return half ? ChannelType::kHalf : ChannelType::kFloat;
}

}  // namespace umbra::render
