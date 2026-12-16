// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a checkpoint is read back, and a resumed run compared with it. See
// include/umbra/resume/resume.h for why, and
// include/umbra/resume/checkpoint_file.h for the file.
//
// 1. Read every part of the file. Each part is one var of one product, or
//    its counts: the product's index, file, resolution, samples per pixel
//    and ranges of passes, the var's name, kSamplesVar for the counts, and
//    its channels' means, or each pixel's count, over the product's data
//    window, which the part's pixels hold in the order the checkpoint
//    keeps them, every channel of a pixel together. Group the vars by
//    product, in the order of their parts. Every part gives the frame's
//    time code, the first's: a part of another frame refuses the file.
// 2. Read the run's identity and the textures from the first part's header,
//    which every part shares: the version, commit, scene and settings as
//    they are, the layers one per line, "<sha1>  <identifier>", and the
//    textures one per line, "<bytes> <modified ns> <path>".
// 3. Compare the identity with the run's now, part by part, in the order a
//    user would look for the change: umbra, the scene, the settings, the
//    layers, then each texture, whose size and modification time are read
//    again from the disk. Both scenes are canonical paths
//    (CanonicalScenePath), so that any path to the same file matches; a
//    checkpoint written before they were holds the path as it was typed.
// 4. Find the frame in progress among the frames to render, one index
//    after the other.

#include "umbra/resume/resume.h"

// stat and its struct are POSIX's.
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/ext/oiio/oiio.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/film_color.h"
#include "umbra/render/stage_identity.h"
#include "umbra/resume/checkpoint_file.h"

namespace umbra::resume {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The error of a file at `path` that is not a checkpoint of umbra's, for
// `reason`.
Error NotACheckpoint(std::string_view path, std::string_view reason) {
  return {ErrorCode::kUnavailable,
          std::format("cannot read the checkpoint '{}': {}", path, reason)};
}

// The attribute `name` of `part`, if its header has one of type `Value`.
template <typename Value>
std::optional<Value> AttributeOf(const ext::oiio::ExrReadPart& part,
                                 std::string_view name) {
  for (const ext::oiio::ExrReadAttribute& attribute : part.attributes) {
    if (attribute.name == name &&
        std::holds_alternative<Value>(attribute.value)) {
      return std::get<Value>(attribute.value);
    }
  }
  return std::nullopt;
}

// The number `text` is, all of it, if it is one.
template <typename Number>
std::optional<Number> NumberOf(std::string_view text) {
  Number number{};
  const char* const end = std::to_address(text.end());
  const auto [last, error] =
      std::from_chars(std::to_address(text.begin()), end, number);
  if (error != std::errc() || last != end) {
    return std::nullopt;
  }
  return number;
}

// The lines of `text`, those that are not empty.
std::vector<std::string_view> LinesOf(std::string_view text) {
  std::vector<std::string_view> lines;
  for (const auto line : std::views::split(text, '\n')) {
    if (!line.empty()) {
      lines.emplace_back(line.begin(), line.end());
    }
  }
  return lines;
}

// The passes of `text`, as RangesText writes them ("[0,4) [12,16)"), if it
// reads as such.
std::optional<device::PassRanges> RangesOf(std::string_view text) {
  device::PassRanges ranges;
  for (const auto token : std::views::split(text, ' ')) {
    const std::string_view range(token.begin(), token.end());
    const std::size_t comma = range.find(',');
    if (range.size() < 5 || range.front() != '[' || range.back() != ')' ||
        comma == std::string_view::npos) {
      return std::nullopt;
    }
    const auto first = NumberOf<std::uint32_t>(range.substr(1, comma - 1));
    const auto end = NumberOf<std::uint32_t>(
        range.substr(comma + 1, range.size() - comma - 2));
    if (!first.has_value() || !end.has_value() || *end <= *first) {
      return std::nullopt;
    }
    ranges.Add({.first = *first, .end = *end});
  }
  return ranges;
}

// The layers of `text`, one per line, "<sha1>  <identifier>", if it reads
// as such.
std::optional<std::vector<render::LayerDigest>> LayersOf(
    std::string_view text) {
  std::vector<render::LayerDigest> layers;
  for (const std::string_view line : LinesOf(text)) {
    const std::size_t gap = line.find("  ");
    if (gap == std::string_view::npos) {
      return std::nullopt;
    }
    layers.push_back({
        .identifier = std::string(line.substr(gap + 2)),
        .sha1 = std::string(line.substr(0, gap)),
    });
  }
  return layers;
}

// The textures of `text`, one per line, "<bytes> <modified ns> <path>", if
// it reads as such.
std::optional<std::vector<render::FileStamp>> FilesOf(std::string_view text) {
  std::vector<render::FileStamp> files;
  for (const std::string_view line : LinesOf(text)) {
    const std::size_t first = line.find(' ');
    if (first == std::string_view::npos) {
      return std::nullopt;
    }
    const std::size_t second = line.find(' ', first + 1);
    if (second == std::string_view::npos) {
      return std::nullopt;
    }
    const auto bytes = NumberOf<std::uint64_t>(line.substr(0, first));
    const auto modified =
        NumberOf<std::int64_t>(line.substr(first + 1, second - first - 1));
    if (!bytes.has_value() || !modified.has_value()) {
      return std::nullopt;
    }
    files.push_back({
        .path = std::string(line.substr(second + 1)),
        .bytes = *bytes,
        .modified_ns = *modified,
    });
  }
  return files;
}

// The resolution of `part`'s product: its umbra:resolution, "<width>
// <height>", or, in a checkpoint written before every part shared one
// display window, the part's display window. None when the attribute is
// not two numbers.
std::optional<std::array<std::int32_t, 2>> ResolutionOf(
    const ext::oiio::ExrReadPart& part) {
  const auto text = AttributeOf<std::string>(part, "umbra:resolution");
  if (!text.has_value()) {
    return part.resolution;
  }
  const std::string_view view = *text;
  const std::size_t space = view.find(' ');
  if (space == std::string_view::npos) {
    return std::nullopt;
  }
  const auto width = NumberOf<std::int32_t>(view.substr(0, space));
  const auto height = NumberOf<std::int32_t>(view.substr(space + 1));
  if (!width.has_value() || !height.has_value()) {
    return std::nullopt;
  }
  return std::array<std::int32_t, 2>{*width, *height};
}

// The product of `frame` at `index`, made when the frame has fewer.
render::CheckpointProduct& ProductAt(render::CheckpointFrame& frame,
                                     std::size_t index) {
  if (frame.products.size() <= index) {
    frame.products.resize(index + 1);
  }
  return frame.products.at(index);
}

// Adds the values of `part`, the counts of `product` when `var` is
// kSamplesVar, or else its var of that name, as XYZ when the part says its
// values are kXyzValue, to `product`. Gives why it cannot, when the part's
// channels are not those of counts.
std::expected<void, std::string> AddValues(std::string var,
                                           ext::oiio::ExrReadPart part,
                                           render::CheckpointProduct& product) {
  if (var == kSamplesVar) {
    if (part.channels.size() != 1) {
      return std::unexpected(std::format(
          "its part '{}' holds counts of more than one channel", part.name));
    }
    product.samples = std::move(part.pixels);
    return {};
  }
  const bool xyz =
      AttributeOf<std::string>(part, "umbra:value") == std::string(kXyzValue);
  product.vars.push_back({
      .name = std::move(var),
      .channels = static_cast<std::uint32_t>(part.channels.size()),
      .value = xyz ? render::FilmValue::kXyz : render::FilmValue::kAsShown,
      .means = std::move(part.pixels),
  });
  return {};
}

// Adds `part`, one var of one product or its counts, of a file of `parts`
// parts, to `frame`, the product's figures with it. Gives why it cannot,
// when the part lacks one of them, or is of a product the file cannot hold:
// each product has a part of its own at least, so its index is below
// `parts`, and an index beyond must not make room for billions of products.
std::expected<void, std::string> AddPart(ext::oiio::ExrReadPart part,
                                         std::size_t parts,
                                         render::CheckpointFrame& frame) {
  const auto index = AttributeOf<std::int32_t>(part, "umbra:product");
  const auto samples = AttributeOf<std::int32_t>(part, "umbra:samplesPerPixel");
  const auto ranges =
      RangesOf(AttributeOf<std::string>(part, "umbra:passRanges").value_or(""));
  auto var = AttributeOf<std::string>(part, "umbra:var");
  const auto resolution = ResolutionOf(part);
  if (!index.has_value() || *index < 0 || !samples.has_value() ||
      *samples < 0 || !ranges.has_value() || !var.has_value() ||
      !resolution.has_value()) {
    return std::unexpected(
        std::format("its part '{}' lacks the product, resolution, samples, "
                    "passes or var",
                    part.name));
  }
  if (std::cmp_greater_equal(*index, parts)) {
    return std::unexpected(
        std::format("its part '{}' is of product {}, which a file of {} parts "
                    "cannot hold",
                    part.name, *index, parts));
  }
  render::CheckpointProduct& product =
      ProductAt(frame, static_cast<std::size_t>(*index));
  product.file = AttributeOf<std::string>(part, "umbra:file").value_or("");
  product.resolution = *resolution;
  product.data_origin = part.data_origin;
  product.data_size = part.data_size;
  product.samples_per_pixel = static_cast<std::uint32_t>(*samples);
  product.ranges = *ranges;
  return AddValues(*std::move(var), std::move(part), product);
}

// The identity of the run, and the frame's time code and textures, from
// the header of `part`, the first. Gives why it cannot, when it lacks one.
std::expected<StoredCheckpoint, std::string> RunOf(
    const ext::oiio::ExrReadPart& part) {
  auto layers =
      LayersOf(AttributeOf<std::string>(part, "umbra:layers").value_or(""));
  auto files =
      FilesOf(AttributeOf<std::string>(part, "umbra:files").value_or(""));
  auto version = AttributeOf<std::string>(part, "umbra:version");
  auto scene = AttributeOf<std::string>(part, "umbra:scene");
  auto settings = AttributeOf<std::string>(part, "umbra:settings");
  if (!layers.has_value() || !files.has_value() || !version.has_value() ||
      !scene.has_value() || !settings.has_value()) {
    return std::unexpected("its header lacks the identity of its run");
  }
  StoredCheckpoint stored;
  stored.identity = {
      .umbra = *std::move(version),
      .commit = AttributeOf<std::string>(part, "umbra:commit").value_or(""),
      .scene = *std::move(scene),
      .settings = *std::move(settings),
      .layers = *std::move(layers),
  };
  stored.frame.files = *std::move(files);
  return stored;
}

// The size and modification time of the file at `path` now, both 0 when
// it cannot be read, as the checkpoint stamps it.
render::FileStamp StampOf(const std::string& path) {
  struct stat status{};
  if (stat(path.c_str(), &status) != 0) {
    return {.path = path, .bytes = 0, .modified_ns = 0};
  }
  constexpr std::int64_t kNanosecondsPerSecond = 1'000'000'000;
  return {
      .path = path,
      .bytes = static_cast<std::uint64_t>(status.st_size),
      .modified_ns = (static_cast<std::int64_t>(status.st_mtim.tv_sec) *
                      kNanosecondsPerSecond) +
                     static_cast<std::int64_t>(status.st_mtim.tv_nsec),
  };
}

// The refusal of a resume whose `what` changed: it was `was`, and is `now`.
Error Changed(std::string_view what, std::string_view was,
              std::string_view now) {
  return {ErrorCode::kInvalidArgument,
          std::format("{} changed: the checkpoint's run had {}, this one "
                      "has {}",
                      what, was.empty() ? "none" : was,
                      now.empty() ? "none" : now)};
}

// Checks that the layers of `now` are those of `stored`, each with its
// digest. Fails as CheckSameRun does, naming the layer.
std::expected<void, Error> CheckLayers(const CheckpointIdentity& stored,
                                       const CheckpointIdentity& now) {
  for (const render::LayerDigest& layer : stored.layers) {
    const auto found = std::ranges::find(now.layers, layer.identifier,
                                         &render::LayerDigest::identifier);
    if (found == now.layers.end()) {
      return std::unexpected(
          Error(ErrorCode::kInvalidArgument,
                std::format("the layer {} is no longer in the stage",
                            layer.identifier)));
    }
    if (found->sha1 != layer.sha1) {
      return std::unexpected(
          Changed(std::format("the layer {}", layer.identifier),
                  std::format("SHA-1 {}", layer.sha1),
                  std::format("SHA-1 {}", found->sha1)));
    }
  }
  for (const render::LayerDigest& layer : now.layers) {
    if (!std::ranges::contains(stored.layers, layer.identifier,
                               &render::LayerDigest::identifier)) {
      return std::unexpected(
          Error(ErrorCode::kInvalidArgument,
                std::format("the stage has a layer it did not have: {}",
                            layer.identifier)));
    }
  }
  return {};
}

// Checks that each of `files` has the size and modification time it had.
// Fails as CheckSameRun does, naming the file.
std::expected<void, Error> CheckFiles(
    std::span<const render::FileStamp> files) {
  for (const render::FileStamp& file : files) {
    const render::FileStamp now = StampOf(file.path);
    if (now.bytes != file.bytes || now.modified_ns != file.modified_ns) {
      return std::unexpected(Changed(std::format("the texture {}", file.path),
                                     std::format("{} bytes, modified at {} ns",
                                                 file.bytes, file.modified_ns),
                                     std::format("{} bytes, modified at {} ns",
                                                 now.bytes, now.modified_ns)));
    }
  }
  return {};
}

}  // namespace

std::expected<StoredCheckpoint, Error> ReadCheckpoint(std::string_view path) {
  auto parts = ext::oiio::ReadMultipartExr(path);
  if (!parts.has_value()) {
    return std::unexpected(parts.error());
  }
  if (parts->empty()) {
    return std::unexpected(NotACheckpoint(path, "it has no part"));
  }
  auto stored = RunOf(parts->front());
  if (!stored.has_value()) {
    return std::unexpected(NotACheckpoint(path, stored.error()));
  }
  stored->frame.time_code = AttributeOf<double>(parts->front(), "umbra:frame");
  for (ext::oiio::ExrReadPart& part : *parts) {
    if (AttributeOf<double>(part, "umbra:frame") != stored->frame.time_code) {
      return std::unexpected(NotACheckpoint(
          path, std::format("its part '{}' is of another frame than its first",
                            part.name)));
    }
    if (auto added = AddPart(std::move(part), parts->size(), stored->frame);
        !added.has_value()) {
      return std::unexpected(NotACheckpoint(path, added.error()));
    }
  }
  return *std::move(stored);
}

std::expected<void, Error> CheckSameRun(const StoredCheckpoint& stored,
                                        const CheckpointIdentity& now) {
  const CheckpointIdentity& run = stored.identity;
  if (run.umbra != now.umbra) {
    return std::unexpected(Changed("umbra's version", run.umbra, now.umbra));
  }
  if (run.commit != now.commit) {
    return std::unexpected(
        Changed("the commit umbra was built from", run.commit, now.commit));
  }
  if (run.scene != now.scene) {
    return std::unexpected(Changed("the scene", run.scene, now.scene));
  }
  if (run.settings != now.settings) {
    return std::unexpected(
        Changed("the render settings", run.settings, now.settings));
  }
  return CheckLayers(run, now).and_then(
      [&stored] { return CheckFiles(stored.frame.files); });
}

std::expected<std::uint64_t, Error> FirstFrameToRender(
    const StoredCheckpoint& stored, std::uint64_t count,
    const TimeCodeAt& time_code_at) {
  for (std::uint64_t index = 0; index < count; ++index) {
    if (time_code_at(index) == stored.frame.time_code) {
      return index;
    }
  }
  return std::unexpected(
      Error(ErrorCode::kInvalidArgument,
            "the frame of its checkpoint is not among the frames to "
            "render: --frames or --step changed"));
}

}  // namespace umbra::resume
