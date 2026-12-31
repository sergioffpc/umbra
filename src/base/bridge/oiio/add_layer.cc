// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the OpenImageIO bridge adds a layer to an OpenEXR file that exists.
// include/umbra/base/bridge/oiio/oiio.h says what AddExrLayer keeps of the
// file.
//
// 1. Open the file, check that it has one part, and read its spec and every
//    channel of every pixel as floats. A half becomes a float with the same
//    value, and becomes the same half again when it is written.
// 2. Build the new spec from the old one: the channels of a layer of the same
//    name are left out, and the new layer's channels come last, each with its
//    format. The new attributes are set over the old ones. Every other
//    attribute stays as it was read.
// 3. Interleave the kept channels and the new layer, and write them through a
//    temporary file, as WriteExr does (src/base/bridge/oiio/whole_file.h). The
//    caller's check runs once the temporary file is closed, and before the
//    rename.

#include <OpenImageIO/imageio.h>
#include <OpenImageIO/nsversions.h>
#include <OpenImageIO/span.h>
#include <OpenImageIO/typedesc.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "exr_access.h"
#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/quantity.h"
#include "whole_file.h"

namespace umbra::base::bridge::oiio {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The one part of an OpenEXR file, read whole: its spec, and every channel of
// every pixel as floats, interleaved.
struct WholePart {
  // The spec, with every attribute of the header.
  OIIO::ImageSpec spec;
  // The pixels, every channel of a pixel together, in the spec's order.
  std::vector<float> pixels;
};

// Reads the file `file`, which has one part, whole. Fails with kNotFound when
// it does not exist, with kInvalidArgument when it has more than one part, and
// with kUnavailable when it cannot be read.
std::expected<WholePart, Error> ReadWholePart(std::string_view file) {
  auto input = OpenExr(file);
  if (!input.has_value()) {
    return std::unexpected(input.error());
  }
  OIIO::ImageInput& opened = **input;
  if (opened.seek_subimage(1, 0)) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("'{}' has more than one part", file)));
  }
  // The seek to a part that is not there leaves an error behind.
  static_cast<void>(opened.geterror());
  if (!opened.seek_subimage(0, 0)) {
    return std::unexpected(CannotRead(file, opened.geterror()));
  }
  WholePart part{.spec = opened.spec(), .pixels = {}};
  part.pixels.resize(static_cast<std::size_t>(part.spec.width) *
                     static_cast<std::size_t>(part.spec.height) *
                     static_cast<std::size_t>(part.spec.nchannels));
  if (!opened.read_image(0, 0, 0, part.spec.nchannels,
                         OIIO::span<float>(part.pixels))) {
    return std::unexpected(CannotRead(file, opened.geterror()));
  }
  return part;
}

// The indices of the channels of `spec` that are not of the layer `layer`,
// which AddExrLayer keeps.
std::vector<int> KeptChannels(const OIIO::ImageSpec& spec,
                              std::string_view layer) {
  const std::string prefix = std::format("{}.", layer);
  std::vector<int> kept;
  for (int channel = 0; channel < spec.nchannels; ++channel) {
    if (!spec.channelnames.at(static_cast<std::size_t>(channel))
             .starts_with(prefix)) {
      kept.push_back(channel);
    }
  }
  return kept;
}

// `old` with the channels `kept` alone, then the channels of `layer`, and with
// `attributes` set. Every channel keeps its format. As in ChannelsOf, formats
// that are all equal become the spec's format.
OIIO::ImageSpec SpecWithLayer(const OIIO::ImageSpec& old,
                              std::span<const int> kept, const ExrLayer& layer,
                              std::span<const ExrAttribute> attributes) {
  OIIO::ImageSpec spec = old;
  spec.channelnames.clear();
  spec.channelformats.clear();
  for (const int channel : kept) {
    spec.channelnames.push_back(
        old.channelnames.at(static_cast<std::size_t>(channel)));
    spec.channelformats.push_back(old.channelformat(channel));
  }
  for (const std::string_view channel : layer.channels) {
    spec.channelnames.push_back(std::format("{}.{}", layer.name, channel));
    spec.channelformats.emplace_back(layer.format == ChannelFormat::kHalf
                                         ? OIIO::TypeDesc::HALF
                                         : OIIO::TypeDesc::FLOAT);
  }
  spec.nchannels = static_cast<int>(spec.channelnames.size());
  const std::vector<OIIO::TypeDesc>& formats = spec.channelformats;
  const bool is_uniform =
      std::ranges::all_of(formats, [&formats](const OIIO::TypeDesc& format) {
        return format == formats.front();
      });
  spec.format = is_uniform ? formats.front() : OIIO::TypeDesc::FLOAT;
  if (is_uniform) {
    spec.channelformats.clear();
  }
  SetAttributes(spec, attributes);
  return spec;
}

// The pixels of `part`, with the channels `kept` alone, then those of `layer`,
// interleaved.
std::vector<float> PixelsWithLayer(const WholePart& part,
                                   std::span<const int> kept,
                                   const ExrLayer& layer) {
  const auto old = static_cast<std::size_t>(part.spec.nchannels);
  const std::size_t added = layer.channels.size();
  const std::size_t channels = kept.size() + added;
  const std::size_t pixels = old == 0 ? 0 : part.pixels.size() / old;
  std::vector<float> interleaved(pixels * channels);
  const std::span<float> out = interleaved;
  const std::span<const float> source = part.pixels;
  for (std::size_t pixel = 0; pixel < pixels; ++pixel) {
    const std::span<float> target = out.subspan(pixel * channels, channels);
    const std::span<const float> from = source.subspan(pixel * old, old);
    for (std::size_t index = 0; index < kept.size(); ++index) {
      target.subspan(index, 1).front() =
          from.subspan(static_cast<std::size_t>(kept.subspan(index, 1).front()),
                       1)
              .front();
    }
    std::ranges::copy(layer.pixels.subspan(pixel * added, added),
                      target.subspan(kept.size()).begin());
  }
  return interleaved;
}

// Writes `spec` and `pixels` to `path`, the temporary file of `file`. Fails
// with kUnavailable and OpenImageIO's reason.
std::expected<void, Error> WriteSpecTo(std::string_view file,
                                       const OIIO::ImageSpec& spec,
                                       std::span<const float> pixels,
                                       const std::filesystem::path& path) {
  const std::unique_ptr<OIIO::ImageOutput> output =
      OIIO::ImageOutput::create("openexr");
  if (output == nullptr) {
    return std::unexpected(CannotWrite(file, OIIO::geterror()));
  }
  if (!output->open(path.string(), spec) ||
      !output->write_image(OIIO::TypeDesc::FLOAT, pixels.data()) ||
      !output->close()) {
    return std::unexpected(CannotWrite(file, output->geterror()));
  }
  return {};
}

// Adds `addition` to `part`, its file read whole, and replaces the file. See
// AddExrLayer.
std::expected<ExrWritten, Error> ReplaceWithLayer(const ExrAddition& addition,
                                                  const WholePart& part) {
  const ExrLayer& layer = addition.layer;
  const std::size_t expected = static_cast<std::size_t>(part.spec.width) *
                               static_cast<std::size_t>(part.spec.height) *
                               layer.channels.size();
  if (layer.pixels.size() != expected) {
    return std::unexpected(
        Error(ErrorCode::kInternal,
              std::format("{}: layer {} has {} values, not {}", addition.file,
                          layer.name, layer.pixels.size(), expected)));
  }
  const std::vector<int> kept = KeptChannels(part.spec, layer.name);
  const OIIO::ImageSpec spec =
      SpecWithLayer(part.spec, kept, layer, addition.attributes);
  const std::vector<float> pixels = PixelsWithLayer(part, kept, layer);
  const auto write = [&](const std::filesystem::path& temporary) {
    return WriteSpecTo(addition.file, spec, pixels, temporary).and_then([&] {
      return addition.check ? addition.check() : std::expected<void, Error>();
    });
  };
  return WriteThenRename(addition.file, write)
      .transform([&](quantity::Bytes bytes) {
        return ExrWritten{
            .bytes = bytes,
            .channels = static_cast<std::uint64_t>(spec.nchannels),
        };
      });
}

}  // namespace

std::expected<ExrWritten, Error> AddExrLayer(const ExrAddition& addition) {
  std::expected<WholePart, Error> part =
      std::unexpected(Error(ErrorCode::kInternal, "the file is not read yet"));
  try {
    part = ReadWholePart(addition.file);
  } catch (const std::exception& exception) {
    return std::unexpected(CannotRead(addition.file, exception.what()));
  }
  if (!part.has_value()) {
    return std::unexpected(part.error());
  }
  return ReplaceWithLayer(addition, *part);
}

}  // namespace umbra::base::bridge::oiio
