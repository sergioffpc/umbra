// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the OpenImageIO bridge writes and reads OpenEXR files.
// include/umbra/base/bridge/oiio/oiio.h says what a layer, a window and a part
// are, and include/umbra/contract/product/render_vars.h a render product.
//
// OpenImageIO takes the description of an image, its spec, and its pixels
// interleaved: all the channels of the first pixel, then those of the second.
//
// How an OpenEXR file is written:
// 1. Check that every layer holds one value per channel per pixel of the data
//    window.
// 2. Create the file's missing parent directories.
// 3. Build its spec: the data and display windows, and the channels, named
//    "<layer>.<channel>", with their formats. Add ZIP compression, the camera's
//    matrices, the pixel aspect ratio and the chromaticities. Add the software,
//    the frame and the frame rate.
// 4. Interleave the layers into one array. Write it as floats into the
//    temporary file, the file's name with .tmp appended. OpenImageIO stores
//    each channel in its format.
// 5. Rename the temporary file over the file, so the file is never half
//    written. On any failure, remove the temporary file.
//
// WriteThenRename does steps 2 and 5 for every kind of file. It also names the
// temporary file of step 4.
//
// A multipart file is written the same way, with one spec per part. Every
// channel is float. Each spec carries the part's name and attributes. The
// temporary file opens with every part's spec, and each part is appended in
// turn. Then fsync flushes it, so the disk holds the file before the rename.
//
// How the R, G and B of a layer are read:
// 1. Open the file. Find the channels "<layer>.R", "<layer>.G" and "<layer>.B",
//    in whatever order the file keeps them.
// 2. Read, as floats, the channels from the first of the three to the last. One
//    read decompresses the file's rows once.
// 3. Pick R, G and B of each pixel out of that range.
//
// How a multipart file is read back:
// 1. Open the file. OpenImageIO calls each part a subimage, and goes to each in
//    turn, until it finds none.
// 2. Take each part's name, windows and channel names. Take the attributes of
//    its header that are strings, integers, doubles or made of floats.
// 3. Read every channel of the part as floats, interleaved as written.

#include "umbra/base/bridge/oiio/oiio.h"

#include <OpenImageIO/hash.h>
#include <OpenImageIO/imageio.h>
#include <OpenImageIO/nsversions.h>
#include <OpenImageIO/span.h>
#include <OpenImageIO/typedesc.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/rational.h"
#include "umbra/base/quantity/time_code.h"

// open, read, fsync and close are POSIX's.
#include <fcntl.h>
#include <unistd.h>

namespace umbra::base::bridge::oiio {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// Sets a global integer attribute of OpenImageIO. Fails with kUnavailable
// and OpenImageIO's reason when OpenImageIO rejects it.
std::expected<void, Error> SetAttribute(std::string_view name, int value) {
  if (!OIIO::attribute(name, value)) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("OpenImageIO: cannot set {} to {}: {}", name, value,
                          OIIO::geterror())));
  }
  return {};
}

// The error "cannot write '<file>': <reason>", with kUnavailable.
Error CannotWrite(std::string_view file, std::string_view reason) {
  return {ErrorCode::kUnavailable,
          std::format("cannot write '{}': {}", file, reason)};
}

// Writes the file `file` whole or not at all, and gives its size in bytes.
// It creates the missing parent directories. `write` writes the temporary
// file `<file>.tmp`, given as a path. Then the temporary file is renamed
// over `file`. On any failure, the temporary file is removed and `file`
// stays as it was. It catches what `write` throws. Fails with kUnavailable
// and the reason, from `write` or from the system.
template <typename Write>
  requires std::is_invocable_r_v<std::expected<void, Error>, const Write&,
                                 const std::filesystem::path&>
std::expected<quantity::Bytes, Error> WriteThenRename(std::string_view file,
                                                      const Write& write) {
  const std::filesystem::path target(file);
  const std::filesystem::path temporary(std::string(file) + ".tmp");
  std::error_code error;
  if (target.has_parent_path()) {
    std::filesystem::create_directories(target.parent_path(), error);
    if (error) {
      return std::unexpected(CannotWrite(file, error.message()));
    }
  }
  std::expected<void, Error> written;
  try {
    written = write(temporary);
  } catch (const std::exception& exception) {
    written = std::unexpected(CannotWrite(file, exception.what()));
  }
  auto bytes = written.and_then([&] -> std::expected<quantity::Bytes, Error> {
    // The size is read before the rename, while no other process can have
    // replaced the file. So it counts the bytes the rename puts in place.
    const std::uintmax_t size = std::filesystem::file_size(temporary, error);
    if (!error) {
      std::filesystem::rename(temporary, target, error);
    }
    if (error) {
      return std::unexpected(CannotWrite(file, error.message()));
    }
    return quantity::Bytes(size);
  });
  if (!bytes.has_value()) {
    std::filesystem::remove(temporary, error);
  }
  return bytes;
}

// The channels of an image: their names, the spec's format, and each
// channel's format when they differ.
struct Channels {
  // "<layer>.<channel>", in the order written.
  std::vector<std::string> names;
  // The spec's format: the format the channels share, or else float.
  OIIO::TypeDesc format = OIIO::TypeDesc::FLOAT;
  // Each channel's format when they differ. Empty otherwise.
  std::vector<OIIO::TypeDesc> formats;
};

// The channels of `image`. When every channel has the same format, that
// format is the spec's, and `formats` is empty. OpenImageIO's OpenEXR writer
// ignores per-channel formats that are all equal, and writes the spec's.
// When the formats differ, they go in `formats`. The spec's format is then
// float, the most precise of them.
Channels ChannelsOf(const ExrImage& image) {
  Channels channels;
  for (const ExrLayer& layer : image.layers) {
    for (const std::string_view channel : layer.channels) {
      channels.names.push_back(std::format("{}.{}", layer.name, channel));
      channels.formats.emplace_back(layer.format == ChannelFormat::kHalf
                                        ? OIIO::TypeDesc::HALF
                                        : OIIO::TypeDesc::FLOAT);
    }
  }
  const std::vector<OIIO::TypeDesc>& formats = channels.formats;
  const bool is_uniform =
      std::ranges::all_of(formats, [&formats](const OIIO::TypeDesc& format) {
        return format == formats.front();
      });
  if (is_uniform && !formats.empty()) {
    channels.format = formats.front();
    channels.formats.clear();
  }
  return channels;
}

// The spec of `image`: its windows, its channels and its metadata.
OIIO::ImageSpec SpecOf(const ExrImage& image) {
  Channels channels = ChannelsOf(image);
  OIIO::ImageSpec spec(image.data_size.at(0), image.data_size.at(1),
                       static_cast<int>(channels.names.size()),
                       channels.format);
  spec.x = image.data_origin.at(0);
  spec.y = image.data_origin.at(1);
  spec.full_x = 0;
  spec.full_y = 0;
  spec.full_width = image.resolution.at(0);
  spec.full_height = image.resolution.at(1);
  spec.channelnames = std::move(channels.names);
  spec.channelformats = std::move(channels.formats);
  spec.attribute("compression", kExrCompression);
  spec.attribute("worldtocamera", OIIO::TypeMatrix44,
                 image.world_to_camera.data());
  spec.attribute("worldtoNDC", OIIO::TypeMatrix44, image.world_to_ndc.data());
  spec.attribute("PixelAspectRatio", image.pixel_aspect_ratio);
  if (image.chromaticities.has_value()) {
    const std::array<float, 8>& chromaticities = *image.chromaticities;
    spec.attribute("chromaticities",
                   OIIO::TypeDesc(OIIO::TypeDesc::FLOAT,
                                  static_cast<int>(chromaticities.size())),
                   chromaticities.data());
  }
  spec.attribute("software", image.software);
  if (image.time_code.has_value()) {
    const double frame = image.time_code->Value();
    spec.attribute("frame", OIIO::TypeDesc::DOUBLE, &frame);
  }
  if (image.frames_per_second.has_value()) {
    // OpenImageIO's rational: two ints, the denominator's bits unsigned.
    // A Rational's denominator is above 0, so its bits are the same.
    const std::array<std::uint32_t, 2> rational{
        static_cast<std::uint32_t>(image.frames_per_second->Numerator()),
        static_cast<std::uint32_t>(image.frames_per_second->Denominator()),
    };
    spec.attribute("framesPerSecond", OIIO::TypeRational, rational.data());
  }
  return spec;
}

// The pixels of `image`'s layers, interleaved. Each pixel holds every
// channel, layer after layer. The pixels follow one another.
std::vector<float> Interleaved(const ExrImage& image, std::size_t channels) {
  const std::size_t pixels = static_cast<std::size_t>(image.data_size.at(0)) *
                             static_cast<std::size_t>(image.data_size.at(1));
  std::vector<float> interleaved(pixels * channels);
  const std::span<float> out = interleaved;
  std::size_t first = 0;
  for (const ExrLayer& layer : image.layers) {
    const std::size_t count = layer.channels.size();
    for (std::size_t pixel = 0; pixel < pixels; ++pixel) {
      std::ranges::copy(layer.pixels.subspan(pixel * count, count),
                        out.subspan((pixel * channels) + first, count).begin());
    }
    first += count;
  }
  return interleaved;
}

// Writes `image` to `path`, the temporary file WriteThenRename gives. Fails
// with kUnavailable and OpenImageIO's reason.
std::expected<void, Error> WriteTo(const ExrImage& image,
                                   const std::filesystem::path& path) {
  const OIIO::ImageSpec spec = SpecOf(image);
  const std::vector<float> pixels =
      Interleaved(image, static_cast<std::size_t>(spec.nchannels));
  const std::unique_ptr<OIIO::ImageOutput> output =
      OIIO::ImageOutput::create("openexr");
  if (output == nullptr) {
    return std::unexpected(CannotWrite(image.file, OIIO::geterror()));
  }
  if (!output->open(path.string(), spec) ||
      !output->write_image(OIIO::TypeDesc::FLOAT, pixels.data()) ||
      !output->close()) {
    return std::unexpected(CannotWrite(image.file, output->geterror()));
  }
  return {};
}

// The number of channels over every layer of `image`.
std::uint64_t ChannelCountOf(const ExrImage& image) {
  std::uint64_t channels = 0;
  for (const ExrLayer& layer : image.layers) {
    channels += layer.channels.size();
  }
  return channels;
}

// The error "cannot read '<file>': <reason>", with kUnavailable.
Error CannotRead(std::string_view file, std::string_view reason) {
  return {ErrorCode::kUnavailable,
          std::format("cannot read '{}': {}", file, reason)};
}

// Opens the OpenEXR file `file` for reading. Fails with kNotFound when the
// file does not exist. Fails with kUnavailable when OpenImageIO cannot open
// it as an OpenEXR file.
std::expected<std::unique_ptr<OIIO::ImageInput>, Error> OpenExr(
    std::string_view file) {
  std::error_code error;
  if (!std::filesystem::exists(std::filesystem::path(file), error)) {
    return std::unexpected(
        Error(ErrorCode::kNotFound, std::format("'{}' does not exist", file)));
  }
  std::unique_ptr<OIIO::ImageInput> input = OIIO::ImageInput::create("openexr");
  if (input == nullptr) {
    return std::unexpected(CannotRead(file, OIIO::geterror()));
  }
  OIIO::ImageSpec spec;
  if (!input->open(std::string(file), spec)) {
    return std::unexpected(CannotRead(file, input->geterror()));
  }
  return input;
}

// The `name` attribute of `spec`, a double or a float, if it has one.
std::optional<double> NumberAttribute(const OIIO::ImageSpec& spec,
                                      std::string_view name) {
  const OIIO::TypeDesc type = spec.getattributetype(name);
  if (type == OIIO::TypeDesc::DOUBLE) {
    std::array<double, 1> value{};
    if (spec.getattribute(name, type, OIIO::span<double>(value))) {
      return value.front();
    }
  } else if (type == OIIO::TypeDesc::FLOAT) {
    std::array<float, 1> value{};
    if (spec.getattribute(name, type, OIIO::span<float>(value))) {
      return static_cast<double>(value.front());
    }
  }
  return std::nullopt;
}

// The framesPerSecond attribute of `spec`, if it has one that a Rational
// holds. OpenImageIO gives OpenEXR's unsigned denominator as the bits of an
// int. A denominator of 2³¹ or more thus reads as negative. It is left out,
// as a denominator of 0 is.
std::optional<quantity::Rational> RateAttribute(const OIIO::ImageSpec& spec) {
  std::array<std::int32_t, 2> rational{};
  if (!spec.getattribute("framesPerSecond", OIIO::TypeRational,
                         OIIO::span<std::int32_t>(rational)) ||
      rational.at(1) <= 0) {
    return std::nullopt;
  }
  return quantity::Rational(rational.at(0), rational.at(1));
}

// The layers of `spec`, each with its channels. See ExrHeader::layers.
std::vector<ExrHeaderLayer> HeaderLayersOf(const OIIO::ImageSpec& spec) {
  std::vector<ExrHeaderLayer> layers;
  for (const std::string& full : spec.channelnames) {
    const std::size_t dot = full.rfind('.');
    const auto name = dot == std::string::npos ? "" : full.substr(0, dot);
    auto layer = std::ranges::find(layers, name, &ExrHeaderLayer::name);
    if (layer == layers.end()) {
      layer = layers.insert(layer, {.name = name, .channels = {}});
    }
    layer->channels.push_back(name.empty() ? full : full.substr(dot + 1));
  }
  return layers;
}

// The header of `spec`, an OpenEXR file's first part.
ExrHeader HeaderOf(const OIIO::ImageSpec& spec) {
  return {
      .display_origin = {spec.full_x, spec.full_y},
      .display_size = {spec.full_width, spec.full_height},
      .data_origin = {spec.x, spec.y},
      .data_size = {spec.width, spec.height},
      .pixel_aspect_ratio = spec.get_float_attribute("PixelAspectRatio", 1.0F),
      .layers = HeaderLayersOf(spec),
      .time_code = NumberAttribute(spec, "frame").transform([](double frame) {
        return quantity::TimeCode(frame);
      }),
      .frames_per_second = RateAttribute(spec),
  };
}

// The index in `spec` of the channel "<layer>.<name>", or "<name>" in the
// layer "", if it has one.
std::optional<int> ChannelIndex(const OIIO::ImageSpec& spec,
                                std::string_view layer, std::string_view name) {
  const std::string full =
      layer.empty() ? std::string(name) : std::format("{}.{}", layer, name);
  const int index = spec.channelindex(full);
  return index < 0 ? std::nullopt : std::optional<int>(index);
}

// The indices in `spec` of the R, G and B channels of `layer`, of the file
// `file`. Fails with kInvalidArgument when it lacks one.
std::expected<std::array<int, 3>, Error> RgbIndices(const OIIO::ImageSpec& spec,
                                                    std::string_view file,
                                                    std::string_view layer) {
  constexpr std::array<std::string_view, 3> kNames{"R", "G", "B"};
  std::array<int, 3> indices{};
  for (std::size_t component = 0; component < indices.size(); ++component) {
    const auto index = ChannelIndex(spec, layer, kNames.at(component));
    if (!index.has_value()) {
      return std::unexpected(
          Error(ErrorCode::kInvalidArgument,
                std::format("'{}': the layer '{}' has no channel {}", file,
                            layer, kNames.at(component))));
    }
    indices.at(component) = *index;
  }
  return indices;
}

// Picks the R, G and B of each pixel out of `channels`. Each pixel holds
// `run` channels, from the channel `first`. R, G and B are at `indices`.
std::vector<float> PickRgb(std::span<const float> channels, std::size_t run,
                           int first, const std::array<int, 3>& indices) {
  const std::size_t pixels = channels.size() / run;
  std::vector<float> rgb(pixels * 3);
  const std::span<float> picked = rgb;
  for (std::size_t pixel = 0; pixel < pixels; ++pixel) {
    const std::span<const float> source = channels.subspan(pixel * run, run);
    for (std::size_t component = 0; component < 3; ++component) {
      picked.subspan((pixel * 3) + component, 1).front() =
          source
              .subspan(static_cast<std::size_t>(indices.at(component) - first),
                       1)
              .front();
    }
  }
  return rgb;
}

// Reads the R, G and B of `layer` from `input`, open on `file`. One read
// takes the contiguous run of channels that holds them. See ReadExrRgb.
std::expected<std::vector<float>, Error> ReadRgb(OIIO::ImageInput& input,
                                                 std::string_view file,
                                                 std::string_view layer) {
  const OIIO::ImageSpec& spec = input.spec();
  const auto indices = RgbIndices(spec, file, layer);
  if (!indices.has_value()) {
    return std::unexpected(indices.error());
  }
  const int first = std::ranges::min(*indices);
  const int end = std::ranges::max(*indices) + 1;
  const auto run = static_cast<std::size_t>(end - first);
  std::vector<float> channels(static_cast<std::size_t>(spec.width) *
                              static_cast<std::size_t>(spec.height) * run);
  if (!input.read_image(0, 0, first, end, OIIO::span<float>(channels))) {
    return std::unexpected(CannotRead(file, input.geterror()));
  }
  return PickRgb(channels, run, first, *indices);
}

// The attributes of `spec` that are strings, ints, doubles or floats, as
// ReadMultipartExr gives them.
std::vector<ExrReadAttribute> ReadAttributesOf(const OIIO::ImageSpec& spec) {
  std::vector<ExrReadAttribute> attributes;
  for (const OIIO::ParamValue& value : spec.extra_attribs) {
    const OIIO::TypeDesc type = value.type();
    if (type == OIIO::TypeDesc::STRING) {
      attributes.push_back(
          {.name = value.name().string(), .value = value.get_string()});
    } else if (type == OIIO::TypeDesc::INT) {
      attributes.push_back(
          {.name = value.name().string(), .value = value.get_int()});
    } else if (type == OIIO::TypeDesc::DOUBLE) {
      attributes.push_back(
          {.name = value.name().string(), .value = value.get<double>()});
    } else if (type.basetype == OIIO::TypeDesc::FLOAT) {
      const auto floats = value.as_cspan<float>();
      attributes.push_back({
          .name = value.name().string(),
          .value = std::vector<float>(floats.begin(), floats.end()),
      });
    }
  }
  return attributes;
}

// Reads the part `part` of `input`, with its pixels as floats. `input` is
// open on `file`, and already sought to the part.
std::expected<ExrReadPart, Error> ReadPart(OIIO::ImageInput& input,
                                           std::string_view file, int part) {
  const OIIO::ImageSpec& spec = input.spec();
  ExrReadPart read{
      .name = spec.get_string_attribute("name"),
      .resolution = {spec.full_width, spec.full_height},
      .data_origin = {spec.x, spec.y},
      .data_size = {spec.width, spec.height},
      .channels = spec.channelnames,
      .pixels = std::vector<float>(static_cast<std::size_t>(spec.width) *
                                   static_cast<std::size_t>(spec.height) *
                                   static_cast<std::size_t>(spec.nchannels)),
      .attributes = ReadAttributesOf(spec),
  };
  if (!input.read_image(part, 0, 0, spec.nchannels,
                        OIIO::span<float>(read.pixels))) {
    return std::unexpected(CannotRead(file, input.geterror()));
  }
  return read;
}

// Sets the attribute `name` of `spec` to `value`. A string or an int goes
// in as OIIO takes it. A double is stored as a double explicitly, since
// OIIO would take it as a float.
template <typename Value>
void SetAttribute(OIIO::ImageSpec& spec, std::string_view name,
                  const Value& value) {
  if constexpr (std::is_same_v<Value, double>) {
    spec.attribute(name, OIIO::TypeDesc::DOUBLE, &value);
  } else {
    spec.attribute(name, value);
  }
}

// The spec of `part`: its windows, its float channels, its name and its
// attributes.
OIIO::ImageSpec SpecOf(const ExrPart& part) {
  std::vector<std::string> names;
  for (const ExrLayer& layer : part.layers) {
    for (const std::string_view channel : layer.channels) {
      names.push_back(std::format("{}.{}", layer.name, channel));
    }
  }
  OIIO::ImageSpec spec(part.data_size.at(0), part.data_size.at(1),
                       static_cast<int>(names.size()), OIIO::TypeDesc::FLOAT);
  spec.x = part.data_origin.at(0);
  spec.y = part.data_origin.at(1);
  spec.full_x = 0;
  spec.full_y = 0;
  spec.full_width = part.resolution.at(0);
  spec.full_height = part.resolution.at(1);
  spec.channelnames = std::move(names);
  spec.attribute("compression", kExrCompression);
  spec.attribute("name", part.name);
  for (const ExrAttribute& attribute : part.attributes) {
    std::visit(
        [&spec, &attribute](const auto& value) {
          SetAttribute(spec, attribute.name, value);
        },
        attribute.value);
  }
  return spec;
}

// The pixels of `part`'s layers, interleaved as Interleaved does it.
std::vector<float> InterleavedOf(const ExrPart& part, std::size_t channels) {
  const ExrImage image{
      .file = {},
      .resolution = part.resolution,
      .data_origin = part.data_origin,
      .data_size = part.data_size,
      .layers = part.layers,
      .world_to_camera = {},
      .world_to_ndc = {},
      .pixel_aspect_ratio = 1.0F,
      .chromaticities = std::nullopt,
      .software = {},
      .time_code = std::nullopt,
      .frames_per_second = std::nullopt,
  };
  return Interleaved(image, channels);
}

// Flushes the file at `path` to the disk. `file` names it in an error.
// Fails with kUnavailable and the system's reason.
std::expected<void, Error> Flush(std::string_view file,
                                 const std::filesystem::path& path) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): POSIX's open.
  const int descriptor = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (descriptor < 0) {
    return std::unexpected(
        CannotWrite(file, std::system_category().message(errno)));
  }
  const bool flushed = fsync(descriptor) == 0;
  const int error = errno;
  close(descriptor);
  if (!flushed) {
    return std::unexpected(
        CannotWrite(file, std::system_category().message(error)));
  }
  return {};
}

// Writes `parts` to `path`, the temporary file of `file`, and flushes it.
// Fails with kUnavailable and the reason, from OpenImageIO or the system.
std::expected<void, Error> WritePartsTo(std::string_view file,
                                        std::span<const ExrPart> parts,
                                        const std::filesystem::path& path) {
  std::vector<OIIO::ImageSpec> specs;
  specs.reserve(parts.size());
  for (const ExrPart& part : parts) {
    specs.push_back(SpecOf(part));
  }
  const std::unique_ptr<OIIO::ImageOutput> output =
      OIIO::ImageOutput::create("openexr");
  if (output == nullptr) {
    return std::unexpected(CannotWrite(file, OIIO::geterror()));
  }
  if (!output->open(path.string(), static_cast<int>(specs.size()),
                    specs.data())) {
    return std::unexpected(CannotWrite(file, output->geterror()));
  }
  for (std::size_t index = 0; index < parts.size(); ++index) {
    const OIIO::ImageSpec& spec = specs.at(index);
    const std::vector<float> pixels =
        InterleavedOf(parts.subspan(index, 1).front(),
                      static_cast<std::size_t>(spec.nchannels));
    if ((index > 0 && !output->open(path.string(), spec,
                                    OIIO::ImageOutput::AppendSubimage)) ||
        !output->write_image(OIIO::TypeDesc::FLOAT, pixels.data())) {
      return std::unexpected(CannotWrite(file, output->geterror()));
    }
  }
  if (!output->close()) {
    return std::unexpected(CannotWrite(file, output->geterror()));
  }
  return Flush(file, path);
}

// The number of channels over every layer of `parts`.
std::uint64_t ChannelCountOf(std::span<const ExrPart> parts) {
  std::uint64_t channels = 0;
  for (const ExrPart& part : parts) {
    for (const ExrLayer& layer : part.layers) {
      channels += layer.channels.size();
    }
  }
  return channels;
}

// Checks that every layer of `part` holds one value per channel per pixel
// of its data window. Fails with kInternal otherwise.
std::expected<void, Error> CheckLayers(std::string_view file,
                                       const ExrPart& part) {
  for (const ExrLayer& layer : part.layers) {
    const std::size_t expected =
        static_cast<std::size_t>(part.data_size.at(0)) *
        static_cast<std::size_t>(part.data_size.at(1)) * layer.channels.size();
    if (layer.pixels.size() != expected) {
      return std::unexpected(Error(
          ErrorCode::kInternal,
          std::format("{}: part {} layer {} has {} values, not {}", file,
                      part.name, layer.name, layer.pixels.size(), expected)));
    }
  }
  return {};
}

// Checks that the file `file` has at least one part. Checks the layers of
// each part as CheckLayers does. Fails with kInternal otherwise.
std::expected<void, Error> CheckParts(std::string_view file,
                                      std::span<const ExrPart> parts) {
  if (parts.empty()) {
    return std::unexpected(Error(ErrorCode::kInternal,
                                 std::format("{}: a file of no part", file)));
  }
  for (const ExrPart& part : parts) {
    if (auto checked = CheckLayers(file, part); !checked.has_value()) {
      return checked;
    }
  }
  return {};
}

// Reads every part of `input`, the multipart file `file`, in the file's
// order.
std::expected<std::vector<ExrReadPart>, Error> ReadParts(
    OIIO::ImageInput& input, std::string_view file) {
  std::vector<ExrReadPart> parts;
  for (int part = 0; input.seek_subimage(part, 0); ++part) {
    auto read = ReadPart(input, file, part);
    if (!read.has_value()) {
      return std::unexpected(read.error());
    }
    parts.push_back(*std::move(read));
  }
  return parts;
}

}  // namespace

std::expected<ExrHeader, Error> ReadExrHeader(std::string_view file) {
  try {
    auto input = OpenExr(file);
    if (!input.has_value()) {
      return std::unexpected(input.error());
    }
    return HeaderOf((*input)->spec());
  } catch (const std::exception& exception) {
    return std::unexpected(CannotRead(file, exception.what()));
  }
}

std::expected<std::vector<float>, Error> ReadExrRgb(std::string_view file,
                                                    std::string_view layer) {
  try {
    auto input = OpenExr(file);
    if (!input.has_value()) {
      return std::unexpected(input.error().code() == ErrorCode::kNotFound
                                 ? CannotRead(file, "it does not exist")
                                 : input.error());
    }
    return ReadRgb(**input, file, layer);
  } catch (const std::exception& exception) {
    return std::unexpected(CannotRead(file, exception.what()));
  }
}

std::expected<std::vector<ExrReadPart>, Error> ReadMultipartExr(
    std::string_view file) {
  try {
    auto input = OpenExr(file);
    if (!input.has_value()) {
      return std::unexpected(input.error());
    }
    return ReadParts(**input, file);
  } catch (const std::exception& exception) {
    return std::unexpected(CannotRead(file, exception.what()));
  }
}

std::expected<ExrWritten, Error> WriteMultipartExr(
    std::string_view file, std::span<const ExrPart> parts) {
  if (auto checked = CheckParts(file, parts); !checked.has_value()) {
    return std::unexpected(checked.error());
  }
  return WriteThenRename(file,
                         [&](const std::filesystem::path& temporary) {
                           return WritePartsTo(file, parts, temporary);
                         })
      .transform([&](quantity::Bytes bytes) {
        return ExrWritten{.bytes = bytes, .channels = ChannelCountOf(parts)};
      });
}

std::string Sha1(std::span<const std::byte> bytes) {
  OIIO::SHA1 digest(bytes.data(), bytes.size());
  return digest.digest();
}

std::expected<std::string, Error> Sha1OfFile(std::string_view path) {
  const auto cannot_read = [path](std::string_view reason) {
    return Error(ErrorCode::kUnavailable,
                 std::format("cannot read '{}': {}", path, reason));
  };
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): POSIX's open.
  const int descriptor = open(std::string(path).c_str(), O_RDONLY | O_CLOEXEC);
  if (descriptor < 0) {
    return std::unexpected(cannot_read(std::system_category().message(errno)));
  }
  constexpr std::size_t kChunk = quantity::kMiB.Value();
  std::vector<std::byte> chunk(kChunk);
  OIIO::SHA1 digest;
  while (true) {
    const auto count = read(descriptor, chunk.data(), chunk.size());
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count < 0) {
      const int error = errno;
      close(descriptor);
      return std::unexpected(
          cannot_read(std::system_category().message(error)));
    }
    if (count == 0) {
      break;
    }
    digest.append(chunk.data(), static_cast<std::size_t>(count));
  }
  close(descriptor);
  return digest.digest();
}

std::expected<ExrWritten, Error> WriteExr(const ExrImage& image) {
  for (const ExrLayer& layer : image.layers) {
    const std::size_t expected =
        static_cast<std::size_t>(image.data_size.at(0)) *
        static_cast<std::size_t>(image.data_size.at(1)) * layer.channels.size();
    if (layer.pixels.size() != expected) {
      return std::unexpected(
          Error(ErrorCode::kInternal,
                std::format("{}: layer {} has {} values, not {}", image.file,
                            layer.name, layer.pixels.size(), expected)));
    }
  }
  return WriteThenRename(image.file,
                         [&](const std::filesystem::path& temporary) {
                           return WriteTo(image, temporary);
                         })
      .transform([&](quantity::Bytes bytes) {
        return ExrWritten{.bytes = bytes, .channels = ChannelCountOf(image)};
      });
}

std::expected<void, Error> Initialize() {
  // Parallel loops run on the process's oneTBB pool. OpenEXR decodes on the
  // calling thread, with no pool of its own (-1: none).
  auto configured = SetAttribute("use_tbb", 1).and_then([] {
    return SetAttribute("exr_threads", -1);
  });
  if (!configured.has_value()) {
    return configured;
  }
  const int version = OIIO::openimageio_version();
  UMBRA_LOG_DEBUG(kOiio, "OpenImageIO {}.{}.{}", version / 10000,
                  version / 100 % 100, version % 100);
  return {};
}

}  // namespace umbra::base::bridge::oiio
