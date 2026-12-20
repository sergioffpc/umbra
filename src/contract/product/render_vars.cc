// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a RenderVar prim's attributes become what umbra renders. The
// sourceType and sourceName give the var's source. The dataType gives its
// channels and their type in the file.
// include/umbra/contract/product/render_vars.h says what each source is, and
// holds the table this file reads.

#include "umbra/contract/product/render_vars.h"

#include <cctype>
#include <cstdint>
#include <optional>
#include <string_view>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/render_product.h"

namespace umbra::contract::product {
namespace {

// The largest trailing count of a USD value type. It is the 4 of float4,
// and the 4 of matrix4d, whose count is the matrix's side.
constexpr std::uint32_t kMaxTypeCount = 4;

// The components of a quaternion (quatf, quath, quatd). A quaternion has a
// real part and an imaginary vector of 3. Its type name carries no count.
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
  // Strip the precision suffix ("f", "h", "d") after the count. The count
  // is then the last character.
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
  // A matrix's count is its side. An N×N matrix holds N² values. So does a
  // frame, a 4×4 transform.
  const bool square = name.starts_with("matrix") || name.starts_with("frame");
  return square ? count * count : count;
}

std::optional<base::quantity::ChannelCount> VarChannels(
    RenderVarSource source, std::string_view data_type) {
  const base::quantity::ChannelCount fixed = RenderVarOf(source).channels;
  const base::quantity::ChannelCount channels =
      fixed != base::quantity::ChannelCount()
          ? fixed
          : base::quantity::ChannelCount(ComponentsOf(data_type));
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

}  // namespace umbra::contract::product
