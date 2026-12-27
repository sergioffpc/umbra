// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The file in memory of fuzz/memory_exr.h, and the bridge's three functions
// over it. The reader takes each field from the front of the bytes left. The
// reader fails as a whole when one field is missing. It never makes room for
// more pixels than the bytes left hold. So whatever the parser allocates
// beyond its input is the parser's doing.

#include "memory_exr.h"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "fuzz.h"
#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::fuzz {
namespace {

using base::bridge::oiio::ExrAttribute;
using base::bridge::oiio::ExrLayer;
using base::bridge::oiio::ExrPart;
using base::bridge::oiio::ExrReadAttribute;
using base::bridge::oiio::ExrReadPart;
using base::core::Error;
using base::core::ErrorCode;

static_assert(std::endian::native == std::endian::little,
              "the corpus is little-endian, as the machines umbra runs on");

// The kind of an attribute's value, in the order of ExrReadAttribute's
// kinds.
enum class AttributeKind : std::uint8_t { kText, kInt, kDouble, kFloats };

// The one file.
std::vector<std::byte>& File() {
  static std::vector<std::byte> file;
  return file;
}

// Reads fields from the front of a file's bytes. Once one field is missing,
// the reader has failed, and every later field reads as 0 or empty.
class FieldReader {
 public:
  // Reads `bytes`, which must outlive it.
  explicit FieldReader(
      std::span<const std::byte> bytes UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : rest_(bytes) {}

  // Whether every field so far was there.
  [[nodiscard]] bool IsWhole() const { return state_ == State::kWhole; }

  // The next `count` bytes; none when fewer are left.
  std::span<const std::byte> Bytes(std::size_t count) {
    if (!IsWhole() || count > rest_.size()) {
      state_ = State::kMissing;
      return {};
    }
    const std::span<const std::byte> bytes = rest_.first(count);
    rest_ = rest_.subspan(count);
    return bytes;
  }

  // The next number.
  template <typename Number>
  Number Next() {
    std::array<std::byte, sizeof(Number)> number{};
    const std::span<const std::byte> bytes = Bytes(number.size());
    if (!bytes.empty()) {
      std::ranges::copy(bytes, number.begin());
    }
    return std::bit_cast<Number>(number);
  }

  // The next text.
  std::string Text() {
    std::string text;
    for (const std::byte character : Bytes(Next<std::uint16_t>())) {
      text.push_back(std::to_integer<char>(character));
    }
    return text;
  }

  // The next `count` floats; none when fewer are left.
  std::vector<float> Floats(std::size_t count) {
    std::vector<float> floats;
    if (count > rest_.size() / sizeof(float)) {
      state_ = State::kMissing;
      return floats;
    }
    floats.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
      floats.push_back(Next<float>());
    }
    return floats;
  }

 private:
  // Whether every field so far was there, or one was missing.
  enum class State : std::uint8_t { kWhole, kMissing };

  // What is left to read.
  std::span<const std::byte> rest_;
  // See IsWhole().
  State state_ = State::kWhole;
};

// The next attribute of `reader`; none when its kind is of no value.
std::optional<ExrReadAttribute> ReadAttribute(FieldReader& reader) {
  ExrReadAttribute attribute{.name = reader.Text(), .value = {}};
  switch (static_cast<AttributeKind>(reader.Next<std::uint8_t>())) {
    case AttributeKind::kText:
      attribute.value = reader.Text();
      return attribute;
    case AttributeKind::kInt:
      attribute.value = reader.Next<std::int32_t>();
      return attribute;
    case AttributeKind::kDouble:
      attribute.value = reader.Next<double>();
      return attribute;
    case AttributeKind::kFloats:
      attribute.value = reader.Floats(reader.Next<std::uint8_t>());
      return attribute;
  }
  return std::nullopt;
}

// The floats of a data window of `size` with `channels` channels. None for a
// window of no pixel.
std::optional<std::size_t> FloatsOf(const std::array<std::int32_t, 2>& size,
                                    std::size_t channels) {
  const auto [width, height] = size;
  if (width < 1 || height < 1) {
    return std::nullopt;
  }
  // Two int32 and a count of at most 255 channels give a product below 2⁷⁰.
  // So the check divides the channels out instead of multiplying them in.
  const std::size_t pixels =
      static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  if (channels != 0 && pixels > SIZE_MAX / channels) {
    return std::nullopt;
  }
  return pixels * channels;
}

// The next part of `reader`; none when it is not whole.
std::optional<ExrReadPart> ReadPart(FieldReader& reader) {
  ExrReadPart part;
  part.name = reader.Text();
  for (std::array<std::int32_t, 2>* const pair :
       {&part.resolution, &part.data_origin, &part.data_size}) {
    for (std::int32_t& value : *pair) {
      value = reader.Next<std::int32_t>();
    }
  }
  const auto channels = reader.Next<std::uint8_t>();
  for (std::size_t index = 0; index < channels; ++index) {
    part.channels.push_back(reader.Text());
  }
  const auto attributes = reader.Next<std::uint8_t>();
  for (std::size_t index = 0; index < attributes; ++index) {
    auto attribute = ReadAttribute(reader);
    if (!attribute.has_value()) {
      return std::nullopt;
    }
    part.attributes.push_back(*std::move(attribute));
  }
  const auto floats = FloatsOf(part.data_size, part.channels.size());
  if (!reader.IsWhole() || !floats.has_value()) {
    return std::nullopt;
  }
  part.pixels = reader.Floats(*floats);
  return reader.IsWhole() ? std::optional(std::move(part)) : std::nullopt;
}

// Appends fields to a file's bytes.
class FieldWriter {
 public:
  // Appends `number`.
  template <typename Number>
  void Add(Number number) {
    const auto bytes =
        std::bit_cast<std::array<std::byte, sizeof(Number)>>(number);
    bytes_.insert(bytes_.end(), bytes.begin(), bytes.end());
  }

  // Appends `count`, which a byte holds.
  void AddCount(std::size_t count) {
    Require(std::in_range<std::uint8_t>(count), "a count fits its byte");
    Add(static_cast<std::uint8_t>(count));
  }

  // Appends `text`.
  void AddText(std::string_view text) {
    Require(std::in_range<std::uint16_t>(text.size()), "a text fits its size");
    Add(static_cast<std::uint16_t>(text.size()));
    for (const char character : text) {
      Add(character);
    }
  }

  // The bytes, taken.
  std::vector<std::byte> Take() && { return std::move(bytes_); }

 private:
  // The fields so far.
  std::vector<std::byte> bytes_;
};

// Appends `attribute` to `writer`.
void AddAttribute(const ExrAttribute& attribute, FieldWriter& writer) {
  writer.AddText(attribute.name);
  std::visit(
      [&writer](const auto& value) {
        using Value = std::remove_cvref_t<decltype(value)>;
        if constexpr (std::is_same_v<Value, std::string_view>) {
          writer.Add(AttributeKind::kText);
          writer.AddText(value);
        } else {
          writer.Add(std::is_same_v<Value, double> ? AttributeKind::kDouble
                                                   : AttributeKind::kInt);
          writer.Add(value);
        }
      },
      attribute.value);
}

// Appends `part`, of one layer, to `writer`. It fails where
// WriteMultipartExr fails.
std::expected<void, Error> AddPart(const ExrPart& part, FieldWriter& writer) {
  Require(part.layers.size() == 1, "a checkpoint's part has one layer");
  const ExrLayer& layer = part.layers.front();
  const auto floats = FloatsOf(part.data_size, layer.channels.size());
  if (!floats.has_value()) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable, "a part holds no pixel"));
  }
  if (layer.pixels.size() != *floats) {
    return std::unexpected(Error(ErrorCode::kInternal,
                                 "a layer does not hold a value per channel "
                                 "per pixel"));
  }
  writer.AddText(part.name);
  for (const std::array<std::int32_t, 2>& pair :
       {part.resolution, part.data_origin, part.data_size}) {
    for (const std::int32_t value : pair) {
      writer.Add(value);
    }
  }
  writer.AddCount(layer.channels.size());
  for (const std::string_view channel : layer.channels) {
    writer.AddText(std::format("{}.{}", layer.name, channel));
  }
  writer.AddCount(part.attributes.size());
  for (const ExrAttribute& attribute : part.attributes) {
    AddAttribute(attribute, writer);
  }
  for (const float value : layer.pixels) {
    writer.Add(value);
  }
  return {};
}

}  // namespace

void SetExrFile(std::span<const std::byte> bytes) {
  File().assign(bytes.begin(), bytes.end());
}

std::span<const std::byte> ExrFile() { return File(); }

}  // namespace umbra::fuzz

namespace umbra::base::bridge::oiio {

std::expected<std::vector<ExrReadPart>, core::Error> ReadMultipartExr(
    std::string_view file) {
  fuzz::FieldReader reader(fuzz::ExrFile());
  std::vector<ExrReadPart> parts;
  const auto count = reader.Next<std::uint8_t>();
  for (std::size_t index = 0; index < count; ++index) {
    auto part = fuzz::ReadPart(reader);
    if (!part.has_value()) {
      return std::unexpected(
          core::Error(core::ErrorCode::kUnavailable,
                      std::format("cannot read '{}': its part {} is not whole",
                                  file, index)));
    }
    parts.push_back(*std::move(part));
  }
  return parts;
}

std::expected<std::vector<ExrReadPart>, core::Error> ReadMultipartHeaders(
    std::string_view file) {
  auto parts = ReadMultipartExr(file);
  if (parts.has_value()) {
    for (ExrReadPart& part : *parts) {
      part.pixels.clear();
    }
  }
  return parts;
}

std::expected<ExrReadPart, core::Error> ReadFirstPartHeader(
    std::string_view file) {
  auto parts = ReadMultipartExr(file);
  if (!parts.has_value()) {
    return std::unexpected(parts.error());
  }
  if (parts->empty()) {
    return std::unexpected(
        core::Error(core::ErrorCode::kUnavailable,
                    std::format("cannot read '{}': it has no part", file)));
  }
  parts->front().pixels.clear();
  return std::move(parts->front());
}

std::expected<ExrWritten, core::Error> WriteMultipartExr(
    std::string_view file, std::span<const ExrPart> parts) {
  static_cast<void>(file);  // Whatever the path, the file is the one.
  fuzz::FieldWriter writer;
  writer.AddCount(parts.size());
  std::uint64_t channels = 0;
  for (const ExrPart& part : parts) {
    if (auto added = fuzz::AddPart(part, writer); !added.has_value()) {
      return std::unexpected(added.error());
    }
    channels += part.layers.front().channels.size();
  }
  fuzz::File() = std::move(writer).Take();
  return ExrWritten{.bytes = quantity::Bytes(fuzz::File().size()),
                    .channels = channels};
}

}  // namespace umbra::base::bridge::oiio
