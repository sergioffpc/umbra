// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a checkpoint file is written; the file is described in checkpoint.h,
// and the thread that writes one every interval in checkpoint_thread.h.
//
// 1. Lay the checkpoint out as parts, one per var of each product, with the
//    run's identity and the product's passes and resolution in every
//    header, and one display window that every part shares.
// 2. Write them through the OpenImageIO bridge, which flushes the file and
//    renames it over the last.

#include "checkpoint.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <iterator>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/session.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/ext/oiio/oiio.h"

namespace umbra {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The names of a var's channels in the checkpoint, the first of them: a
// checkpoint is read back by umbra, which needs only their order.
constexpr std::array<std::string_view, 4> kChannelNames = {
    "R",
    "G",
    "B",
    "A",
};

// `ranges` as half-open ranges: "[0,4) [12,16)".
std::string RangesText(const device::PassRanges& ranges) {
  std::string text;
  for (const device::PassBatch& range : ranges.ranges()) {
    text += std::format("{}[{},{})", text.empty() ? "" : " ", range.first,
                        range.end);
  }
  return text;
}

// `resolution` as its width and height: "1920 1080".
std::string ResolutionText(const std::array<std::int32_t, 2>& resolution) {
  return std::format("{} {}", resolution.at(0), resolution.at(1));
}

// The display window every part of the checkpoint of `frames` shares:
// OpenEXR requires one across the parts of a file, and the products may each
// have a resolution of their own, so the widest width and the tallest
// height, which holds every product's of every frame.
std::array<std::int32_t, 2> SharedResolution(
    std::span<const delegate::CheckpointFrame> frames) {
  std::array<std::int32_t, 2> shared{0, 0};
  for (const delegate::CheckpointFrame& frame : frames) {
    for (const delegate::CheckpointProduct& product : frame.products) {
      shared.at(0) = std::max(shared.at(0), product.resolution.at(0));
      shared.at(1) = std::max(shared.at(1), product.resolution.at(1));
    }
  }
  return shared;
}

// The layers of `identity`, one line each: its SHA-1, two spaces, its
// identifier.
std::string LayersText(const CheckpointIdentity& identity) {
  std::string text;
  for (const delegate::LayerDigest& layer : identity.layers) {
    text += std::format("{}  {}\n", layer.sha1, layer.identifier);
  }
  return text;
}

// The files of `frames`, the first's, one line each: size, modification
// time, path.
std::string FilesText(std::span<const delegate::CheckpointFrame> frames) {
  std::string text;
  if (frames.empty()) {
    return text;
  }
  for (const delegate::FileStamp& file : frames.front().files) {
    text += std::format("{} {} {}\n", file.bytes, file.modified_ns, file.path);
  }
  return text;
}

// A count as an OpenEXR int, which holds every count a render reaches.
std::int32_t IntOf(std::uint64_t count) {
  return static_cast<std::int32_t>(
      std::min<std::uint64_t>(count, std::numeric_limits<std::int32_t>::max()));
}

// The texts of a checkpoint's headers every part shares.
struct RunTexts {
  std::string software;
  std::string layers;
  std::string files;
};

// The var of a product a part holds, with the texts of its header.
struct PartVar {
  // The frame and its position among the frames in progress, the product,
  // its index and the var.
  const delegate::CheckpointFrame* frame;
  std::int32_t position;
  const delegate::CheckpointProduct* product;
  std::size_t index;
  const delegate::CheckpointVar* var;
  // "<product>/<var>", after "next/" for the frame after the oldest.
  std::string name;
  // The product's passes, as RangesText gives them.
  std::string ranges;
  // The product's resolution, as ResolutionText gives it.
  std::string resolution;
};

// The attributes of the header of `part`'s part, of the run `identity`,
// whose shared texts are `run`. They view the texts, which outlive them.
std::vector<ext::oiio::ExrAttribute> AttributesOf(
    const PartVar& part UMBRA_LIFETIMEBOUND,
    const CheckpointIdentity& identity UMBRA_LIFETIMEBOUND,
    const RunTexts& run UMBRA_LIFETIMEBOUND) {
  const delegate::CheckpointProduct& product = *part.product;
  std::vector<ext::oiio::ExrAttribute> attributes;
  if (part.frame->frame.has_value()) {
    attributes.push_back({.name = "umbra:frame", .value = *part.frame->frame});
  }
  if (part.position > 0) {
    attributes.push_back(
        {.name = "umbra:frameInProgress", .value = part.position});
  }
  attributes.push_back({.name = "umbra:product", .value = IntOf(part.index)});
  if (!product.file.empty()) {
    attributes.push_back({.name = "umbra:file", .value = product.file});
  }
  attributes.push_back({.name = "umbra:var", .value = part.var->name});
  attributes.push_back({.name = "umbra:resolution", .value = part.resolution});
  attributes.push_back({
      .name = "umbra:samplesPerPixel",
      .value = IntOf(product.samples_per_pixel),
  });
  attributes.push_back(
      {.name = "umbra:passes", .value = IntOf(product.ranges.passes())});
  attributes.push_back({.name = "umbra:passRanges", .value = part.ranges});
  attributes.push_back({.name = "software", .value = run.software});
  attributes.push_back({.name = "umbra:version", .value = identity.umbra});
  attributes.push_back({.name = "umbra:commit", .value = identity.commit});
  attributes.push_back({.name = "umbra:scene", .value = identity.scene});
  attributes.push_back({.name = "umbra:settings", .value = identity.settings});
  attributes.push_back({.name = "umbra:layers", .value = run.layers});
  attributes.push_back({.name = "umbra:files", .value = run.files});
  return attributes;
}

// The vars of the products of `frame`, at `position` among the frames in
// progress, one per part, with their names and the texts of their
// products' passes.
std::vector<PartVar> PartVarsIn(const delegate::CheckpointFrame& frame
                                    UMBRA_LIFETIMEBOUND,
                                std::int32_t position) {
  std::vector<PartVar> vars;
  const std::string_view prefix = position == 0 ? "" : "next/";
  for (std::size_t index = 0; index < frame.products.size(); ++index) {
    const delegate::CheckpointProduct& product = frame.products.at(index);
    for (const delegate::CheckpointVar& var : product.vars) {
      vars.push_back({
          .frame = &frame,
          .position = position,
          .product = &product,
          .index = index,
          .var = &var,
          .name = std::format("{}{}/{}", prefix, index, var.name),
          .ranges = RangesText(product.ranges),
          .resolution = ResolutionText(product.resolution),
      });
    }
  }
  return vars;
}

// The vars of the products of `frames`, the frames in progress, one per
// part, as PartVarsIn gives them.
std::vector<PartVar> PartVarsOf(
    std::span<const delegate::CheckpointFrame> frames UMBRA_LIFETIMEBOUND) {
  std::vector<PartVar> vars;
  std::int32_t position = 0;
  for (const delegate::CheckpointFrame& frame : frames) {
    std::vector<PartVar> in_frame = PartVarsIn(frame, position);
    vars.insert(vars.end(), std::make_move_iterator(in_frame.begin()),
                std::make_move_iterator(in_frame.end()));
    ++position;
  }
  return vars;
}

// The layer of `part`'s var: its channels, float32, and its means.
ext::oiio::ExrLayer LayerOf(const PartVar& part UMBRA_LIFETIMEBOUND) {
  return {
      .name = part.var->name,
      .channels = std::span(kChannelNames)
                      .first(std::min<std::size_t>(part.var->channels,
                                                   kChannelNames.size())),
      .format = ext::oiio::ChannelFormat::kFloat,
      .pixels = part.var->means,
  };
}

// The digest of `layer`: of its file, or of its text. Fails when the file
// cannot be read.
std::expected<std::string, Error> DigestOf(const delegate::LayerSource& layer) {
  if (layer.file.empty()) {
    return ext::oiio::Sha1(std::as_bytes(std::span(layer.text)));
  }
  return ext::oiio::Sha1OfFile(layer.file);
}

}  // namespace

std::expected<std::chrono::seconds, Error> ParseInterval(
    std::string_view text) {
  const auto invalid = [text] {
    return Error(ErrorCode::kInvalidArgument,
                 std::format("render: --checkpoint-interval: '{}' is no "
                             "interval: a whole number above 0, then s, m or "
                             "h (10m)",
                             text));
  };
  std::uint64_t count = 0;
  const char* const begin = std::to_address(text.begin());
  const auto [end, error] =
      std::from_chars(begin, std::to_address(text.end()), count);
  if (error != std::errc() || end == begin || count == 0) {
    return std::unexpected(invalid());
  }
  const std::string_view unit =
      text.substr(static_cast<std::size_t>(std::distance(begin, end)));
  constexpr std::uint64_t kSecondsPerMinute = 60;
  constexpr std::uint64_t kSecondsPerHour = 3600;
  std::uint64_t scale = 0;
  if (unit.empty() || unit == "s") {
    scale = 1;
  } else if (unit == "m") {
    scale = kSecondsPerMinute;
  } else if (unit == "h") {
    scale = kSecondsPerHour;
  } else {
    return std::unexpected(invalid());
  }
  // A year of seconds is far beyond any render, and far within the type.
  constexpr std::uint64_t kLongest = 366ULL * 24 * kSecondsPerHour;
  if (count > kLongest / scale) {
    return std::unexpected(invalid());
  }
  return std::chrono::seconds(static_cast<std::int64_t>(count * scale));
}

std::string CanonicalScenePath(std::string_view path) {
  std::error_code error;
  const std::filesystem::path canonical =
      std::filesystem::weakly_canonical(std::filesystem::path(path), error);
  return error ? std::string(path) : canonical.string();
}

std::expected<std::vector<delegate::LayerDigest>, Error> DigestLayers(
    std::span<const delegate::LayerSource> layers) {
  std::vector<delegate::LayerDigest> digests;
  digests.reserve(layers.size());
  for (const delegate::LayerSource& layer : layers) {
    auto sha1 = DigestOf(layer);
    if (!sha1.has_value()) {
      return std::unexpected(sha1.error());
    }
    digests.push_back(
        {.identifier = layer.identifier, .sha1 = *std::move(sha1)});
  }
  return digests;
}

std::expected<ext::oiio::ExrWritten, Error> WriteCheckpoint(
    std::string_view path, const CheckpointIdentity& identity,
    std::span<const delegate::CheckpointFrame> frames) {
  if (frames.size() > static_cast<std::size_t>(kMostFramesInProgress)) {
    return std::unexpected(
        Error(ErrorCode::kInternal, std::format("{}: too many frames", path)));
  }
  const RunTexts run{
      .software = std::format("umbra {}", identity.umbra),
      .layers = LayersText(identity),
      .files = FilesText(frames),
  };
  // Built in three passes, each vector whole before the next views it.
  const std::vector<PartVar> vars = PartVarsOf(frames);
  if (vars.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInternal,
              std::format("{}: no frame in progress has a var to keep", path)));
  }
  std::vector<ext::oiio::ExrLayer> layers;
  std::vector<std::vector<ext::oiio::ExrAttribute>> headers;
  layers.reserve(vars.size());
  headers.reserve(vars.size());
  for (const PartVar& part : vars) {
    layers.push_back(LayerOf(part));
    headers.push_back(AttributesOf(part, identity, run));
  }
  const std::array<std::int32_t, 2> resolution = SharedResolution(frames);
  std::vector<ext::oiio::ExrPart> parts;
  parts.reserve(vars.size());
  for (std::size_t index = 0; index < vars.size(); ++index) {
    const PartVar& part = vars.at(index);
    parts.push_back({
        .name = part.name,
        .resolution = resolution,
        .data_origin = part.product->data_origin,
        .data_size = part.product->data_size,
        .layers = std::span(layers).subspan(index, 1),
        .attributes = headers.at(index),
    });
  }
  return ext::oiio::WriteMultipartExr(path, parts);
}

std::expected<void, Error> RemoveCheckpoint(std::string_view path) {
  for (const std::string& file :
       {std::string(path), std::string(path) + ".tmp"}) {
    std::error_code error;
    std::filesystem::remove(file, error);
    if (error) {
      return std::unexpected(
          Error(ErrorCode::kUnavailable,
                std::format("cannot remove the checkpoint '{}': {}", file,
                            error.message())));
    }
  }
  return {};
}

}  // namespace umbra
