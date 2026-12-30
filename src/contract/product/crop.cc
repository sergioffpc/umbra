// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a crop is read and written, and which window of NDC it is.
// include/umbra/contract/product/crop.h explains the crop.
//
// ParseCrop reads the text from left to right, in five steps: the width, an
// "x", the height, then the left and the top offset, each led by its sign. Each
// number is a run of decimal digits alone. Anything left after the last number
// makes the text another form.

#include "umbra/contract/product/crop.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

#include "umbra/base/core/error.h"

namespace umbra::contract::product {
namespace {

using base::core::Error;
using base::core::ErrorCode;

// The error of `text`, which is not a crop.
Error NotACrop(std::string_view text) {
  return {ErrorCode::kInvalidArgument,
          std::format("'{}' is not a crop: give WxH+X+Y, the width and the "
                      "height, then the left and the top pixel, such as "
                      "256x256+812+440",
                      text)};
}

// Reads the decimal digits at the start of `rest`, and drops them from it.
// None when `rest` starts with no digit, or the number is larger than an
// int32_t holds.
std::optional<std::int32_t> TakeNumber(std::string_view& rest) {
  std::uint32_t value = 0;
  const char* const begin = std::to_address(rest.begin());
  const auto read = std::from_chars(begin, std::to_address(rest.end()), value);
  if (read.ec != std::errc() ||
      value > static_cast<std::uint32_t>(
                  std::numeric_limits<std::int32_t>::max())) {
    return std::nullopt;
  }
  rest.remove_prefix(static_cast<std::size_t>(read.ptr - begin));
  return static_cast<std::int32_t>(value);
}

// Reads the sign and the digits at the start of `rest`, and drops them from it.
// None when `rest` starts with neither + nor −, or no number follows.
std::optional<std::int32_t> TakeOffset(std::string_view& rest) {
  if (rest.empty() || (rest.front() != '+' && rest.front() != '-')) {
    return std::nullopt;
  }
  const char sign = rest.front();
  rest.remove_prefix(1);
  return TakeNumber(rest).transform(
      [sign](std::int32_t value) { return sign == '-' ? -value : value; });
}

// Drops `letter` from the start of `rest`. Fails when `rest` starts otherwise.
std::optional<std::string_view> TakeLetter(std::string_view rest, char letter) {
  if (rest.empty() || rest.front() != letter) {
    return std::nullopt;
  }
  rest.remove_prefix(1);
  return rest;
}

// The offset `value`, with its sign in front.
std::string SignedText(std::int32_t value) {
  return value < 0 ? std::format("{}", value) : std::format("+{}", value);
}

}  // namespace

std::expected<Crop, Error> ParseCrop(std::string_view text) {
  std::string_view rest = text;
  const std::optional<std::int32_t> width = TakeNumber(rest);
  const std::optional<std::string_view> after_x = TakeLetter(rest, 'x');
  if (!width.has_value() || !after_x.has_value()) {
    return std::unexpected(NotACrop(text));
  }
  rest = *after_x;
  const std::optional<std::int32_t> height = TakeNumber(rest);
  const std::optional<std::int32_t> left = TakeOffset(rest);
  const std::optional<std::int32_t> top = TakeOffset(rest);
  if (!height.has_value() || !left.has_value() || !top.has_value() ||
      !rest.empty()) {
    return std::unexpected(NotACrop(text));
  }
  if (*width < 1 || *height < 1) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("the crop '{}' holds no pixel: its width and its "
                          "height must each be at least 1",
                          text)));
  }
  return Crop{.size = {*width, *height}, .offset = {*left, *top}};
}

std::string CropText(const Crop& crop) {
  return std::format("{}x{}{}{}", crop.size.at(0), crop.size.at(1),
                     SignedText(crop.offset.at(0)),
                     SignedText(crop.offset.at(1)));
}

std::array<float, 4> CropWindowNdc(
    const Crop& crop, const std::array<std::int32_t, 2>& resolution) {
  const double width = resolution.at(0);
  const double height = resolution.at(1);
  const double left = crop.offset.at(0);
  const double top = crop.offset.at(1);
  return {
      static_cast<float>(left / width),
      static_cast<float>(1.0 - ((top + crop.size.at(1)) / height)),
      static_cast<float>((left + crop.size.at(0)) / width),
      static_cast<float>(1.0 - (top / height)),
  };
}

std::array<float, 4> IntersectWindows(const std::array<float, 4>& one,
                                      const std::array<float, 4>& other) {
  return {
      std::max(one.at(0), other.at(0)),
      std::max(one.at(1), other.at(1)),
      std::min(one.at(2), other.at(2)),
      std::min(one.at(3), other.at(3)),
  };
}

}  // namespace umbra::contract::product
