// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The OpenImageIO bridge: its process settings, and the writing and reading
// of OpenEXR files. The file has no theory of its own; what a render
// product holds is explained in src/delegate/render_vars.h.
//
// How an OpenEXR file is written:
//   1. Check that every layer holds one value per channel per pixel of the
//      data window.
//   2. Create the file's missing parent directories.
//   3. Build its spec: the data and display windows, the channels named
//      "<layer>.<channel>" with their formats, ZIP compression, and the
//      camera's matrices, pixel aspect ratio, software, frame and frame
//      rate.
//   4. Interleave the layers into one array of every channel of a pixel,
//      pixel after pixel, and write it as floats, which OpenImageIO stores
//      in each channel's format, into the file's name with .tmp appended.
//   5. Rename it over the file, so the file is never left half written; on
//      any failure, remove the temporary file.
//
// How the R, G and B of a layer are read:
//   1. Open the file and find the three channels "<layer>.R", "<layer>.G"
//      and "<layer>.B" among its channels, in whatever order it keeps them.
//   2. Read the contiguous run of channels that holds all three, as floats,
//      in one pass over the file's compressed scanlines.
//   3. Pick R, G and B of each pixel out of that run.

#include "umbra/ext/oiio/oiio.h"

#include <OpenImageIO/imageio.h>
#include <OpenImageIO/nsversions.h>
#include <OpenImageIO/span.h>
#include <OpenImageIO/typedesc.h>

#include <algorithm>
#include <array>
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
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/log.h"

namespace umbra::ext::oiio {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// Sets a global integer attribute of OpenImageIO; fails with kUnavailable
// and OpenImageIO's reason when it rejects it.
std::expected<void, Error> SetAttribute(std::string_view name, int value) {
  if (!OIIO::attribute(name, value)) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("OpenImageIO: cannot set {} to {}: {}", name, value,
                          OIIO::geterror())));
  }
  return {};
}

// "cannot write '<file>': <reason>".
Error CannotWrite(std::string_view file, std::string_view reason) {
  return {ErrorCode::kUnavailable,
          std::format("cannot write '{}': {}", file, reason)};
}

// The channels of an image: their names, the format of the spec and, when
// they differ, each channel's format.
struct Channels {
  // "<layer>.<channel>", in the order written.
  std::vector<std::string> names;
  // The spec's format: the channels' common one, or float.
  OIIO::TypeDesc format = OIIO::TypeDesc::FLOAT;
  // Each channel's format when they differ; empty otherwise.
  std::vector<OIIO::TypeDesc> formats;
};

// The channels of `image`. When every channel has the same format, that
// format is the spec's and `formats` is empty, since OpenImageIO's OpenEXR
// writer ignores per-channel formats that are all equal and writes the
// spec's format. When they differ, they are in `formats` and the spec's
// format is float, the most precise of them.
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
  spec.attribute("software", image.software);
  if (image.frame.has_value()) {
    const double frame = *image.frame;
    spec.attribute("frame", OIIO::TypeDesc::DOUBLE, &frame);
  }
  if (image.frames_per_second.has_value()) {
    // OpenImageIO's rational: two ints, the denominator's bits unsigned.
    const std::array<std::uint32_t, 2> rational{
        static_cast<std::uint32_t>(image.frames_per_second->numerator),
        image.frames_per_second->denominator,
    };
    spec.attribute("framesPerSecond", OIIO::TypeRational, rational.data());
  }
  return spec;
}

// The pixels of `image`'s layers, interleaved: every channel of a pixel,
// layer after layer, one pixel after another.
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

// Writes `image` to `path`: a temporary file that WriteExr renames. Fails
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

// The channels of every layer of `image`.
std::uint64_t ChannelCountOf(const ExrImage& image) {
  std::uint64_t channels = 0;
  for (const ExrLayer& layer : image.layers) {
    channels += layer.channels.size();
  }
  return channels;
}

// Replaces `file` with `temporary`, where `image` is written, and gives
// what it wrote. Fails with kUnavailable and the system's reason.
std::expected<ExrWritten, Error> Replace(const ExrImage& image,
                                         const std::filesystem::path& temporary,
                                         const std::filesystem::path& file) {
  std::error_code error;
  // Its size read before the rename, while no other process can have
  // replaced it: the bytes the rename puts in place.
  const std::uintmax_t bytes = std::filesystem::file_size(temporary, error);
  if (!error) {
    std::filesystem::rename(temporary, file, error);
  }
  if (error) {
    return std::unexpected(CannotWrite(image.file, error.message()));
  }
  return ExrWritten{.bytes = bytes, .channels = ChannelCountOf(image)};
}

// "cannot read '<file>': <reason>".
Error CannotRead(std::string_view file, std::string_view reason) {
  return {ErrorCode::kUnavailable,
          std::format("cannot read '{}': {}", file, reason)};
}

// The input of the OpenEXR file `file`, opened. Fails with kNotFound when
// it does not exist, and kUnavailable when OpenImageIO cannot open it as an
// OpenEXR file.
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

// The layer of the channel `channel`: its name before the last dot, or ""
// without one.
std::string_view LayerOf(std::string_view channel) {
  const std::size_t dot = channel.rfind('.');
  return dot == std::string_view::npos ? std::string_view()
                                       : channel.substr(0, dot);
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

// The framesPerSecond attribute of `spec`, if it has one with a
// denominator above 0.
std::optional<ExrRational> RateAttribute(const OIIO::ImageSpec& spec) {
  std::array<std::int32_t, 2> rational{};
  if (!spec.getattribute("framesPerSecond", OIIO::TypeRational,
                         OIIO::span<std::int32_t>(rational)) ||
      rational.at(1) == 0) {
    return std::nullopt;
  }
  // OpenEXR's denominator is unsigned: its bits are kept.
  return ExrRational{
      .numerator = rational.at(0),
      .denominator = static_cast<std::uint32_t>(rational.at(1)),
  };
}

// The header of `spec`, an OpenEXR file's first part.
ExrHeader HeaderOf(const OIIO::ImageSpec& spec) {
  ExrHeader header{
      .display_origin = {spec.full_x, spec.full_y},
      .display_size = {spec.full_width, spec.full_height},
      .data_origin = {spec.x, spec.y},
      .data_size = {spec.width, spec.height},
      .pixel_aspect_ratio = spec.get_float_attribute("PixelAspectRatio", 1.0F),
      .layers = {},
      .frame = NumberAttribute(spec, "frame"),
      .frames_per_second = RateAttribute(spec),
  };
  for (const std::string& channel : spec.channelnames) {
    const std::string_view layer = LayerOf(channel);
    if (std::ranges::find(header.layers, layer) == header.layers.end()) {
      header.layers.emplace_back(layer);
    }
  }
  return header;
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

// The R, G and B of each pixel of `channels`, `run` channels per pixel
// from the channel `first`, at `indices`.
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

// The R, G and B of `layer` read from `input`, opened on `file`, in one
// read of the contiguous run of channels that holds them; see ReadExrRgb.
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
  const std::filesystem::path file(image.file);
  const std::filesystem::path temporary(std::string(image.file) + ".tmp");
  std::error_code error;
  if (file.has_parent_path()) {
    std::filesystem::create_directories(file.parent_path(), error);
    if (error) {
      return std::unexpected(CannotWrite(image.file, error.message()));
    }
  }
  std::expected<void, Error> written;
  try {
    written = WriteTo(image, temporary);
  } catch (const std::exception& exception) {
    written = std::unexpected(CannotWrite(image.file, exception.what()));
  }
  std::expected<ExrWritten, Error> replaced =
      written.and_then([&] { return Replace(image, temporary, file); });
  if (!replaced.has_value()) {
    std::filesystem::remove(temporary, error);
  }
  return replaced;
}

std::expected<void, Error> Initialize() {
  // Parallel loops run on the process's oneTBB pool, and OpenEXR decodes on
  // the calling thread instead of a pool of its own (-1: none).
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

}  // namespace umbra::ext::oiio
