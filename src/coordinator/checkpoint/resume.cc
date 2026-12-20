// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra reads a checkpoint back, and compares a resumed run with it.
// include/umbra/coordinator/checkpoint/resume.h says why. The file's layout is
// in include/umbra/coordinator/checkpoint/checkpoint_file.h.
//
// 1. Read every part of the file. Each part is one var of one product, or
//    the product's counts. A part gives:
//    - the product's index, file, resolution, samples per pixel and ranges
//      of passes;
//    - the var's name, or kSamplesVar for the counts;
//    - the var's means, or each pixel's count, over the product's data
//      window.
//    The part's pixels keep the checkpoint's order, every channel of a pixel
//    together. The reader groups the vars by product, in the order of their
//    parts. Every part must give the first part's time code. A part of
//    another frame refuses the file.
// 2. Read the run's identity and the textures from the first part's header,
//    which every part shares:
//    - the version, commit, scene and settings, as they are;
//    - the layers, one per line: "<sha1>  <identifier>";
//    - the textures, one per line: "<bytes> <modified ns> <path>".
// 3. Compare the identity with the run's identity now, part by part. The
//    order is the one in which a user would look for the change: umbra, the
//    scene, the settings, the layers, then each texture. umbra reads each
//    texture's size and modification time again from the disk. Both scenes
//    are canonical paths (CanonicalScenePath), so any path to the same file
//    matches. A checkpoint may hold the scene's path as typed, not
//    canonical. That path matches only when it is already canonical.
// 4. Find the frame in progress among the frames to render, one index
//    after the other.

#include "umbra/coordinator/checkpoint/resume.h"

#include "umbra/base/quantity/numbered.h"

// stat and its struct are POSIX's.
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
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

#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/product/film_value.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/checkpoint/checkpoint_file.h"

namespace umbra::coordinator::checkpoint {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The error for a file at `path` that is not umbra's checkpoint. `reason`
// says why.
Error NotACheckpoint(std::string_view path, std::string_view reason) {
  return {ErrorCode::kUnavailable,
          std::format("cannot read the checkpoint '{}': {}", path, reason)};
}

// The attribute `name` of `part`, if the part's header has one of type
// `Value`.
template <typename Value>
std::optional<Value> AttributeOf(const base::bridge::oiio::ExrReadPart& part,
                                 std::string_view name) {
  for (const base::bridge::oiio::ExrReadAttribute& attribute :
       part.attributes) {
    if (attribute.name == name &&
        std::holds_alternative<Value>(attribute.value)) {
      return std::get<Value>(attribute.value);
    }
  }
  return std::nullopt;
}

// The time code of the frame `part` belongs to, from its header's
// "umbra:frame", a double. None for a part of the default time.
std::optional<base::quantity::TimeCode> TimeCodeOf(
    const base::bridge::oiio::ExrReadPart& part) {
  return AttributeOf<double>(part, "umbra:frame").transform([](double value) {
    return base::quantity::TimeCode(value);
  });
}

// The number that `text` spells, if all of `text` is one number.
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

// The lines of `text` that are not empty.
std::vector<std::string_view> LinesOf(std::string_view text) {
  std::vector<std::string_view> lines;
  for (const auto line : std::views::split(text, '\n')) {
    if (!line.empty()) {
      lines.emplace_back(line.begin(), line.end());
    }
  }
  return lines;
}

// The passes of `text`, as RangesText writes them: "[0,4) [12,16)".
// Returns none when `text` does not read as such.
std::optional<contract::film::PassRanges> RangesOf(std::string_view text) {
  contract::film::PassRanges ranges;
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
    ranges.Add({
        .first = base::quantity::PassIndex(*first),
        .end = base::quantity::PassIndex(*end),
    });
  }
  return ranges;
}

// The layers of `text`, one per line: "<sha1>  <identifier>". Returns none
// when `text` does not read as such.
std::optional<std::vector<contract::provenance::LayerDigest>> LayersOf(
    std::string_view text) {
  std::vector<contract::provenance::LayerDigest> layers;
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

// The textures of `text`, one per line: "<bytes> <modified ns> <path>".
// Returns none when `text` does not read as such.
std::optional<std::vector<FileStamp>> FilesOf(std::string_view text) {
  std::vector<FileStamp> files;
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
        .bytes = base::quantity::Bytes(*bytes),
        .modified = std::chrono::sys_time<std::chrono::nanoseconds>(
            std::chrono::nanoseconds(*modified)),
    });
  }
  return files;
}

// The resolution of `part`'s product. The resolution is the part's
// umbra:resolution: "<width> <height>". A part without that attribute gives
// its display window instead. Returns none when the attribute is not two
// numbers.
std::optional<std::array<std::int32_t, 2>> ResolutionOf(
    const base::bridge::oiio::ExrReadPart& part) {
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

// The product of `frame` at `index`. The frame grows to hold it when the
// frame has fewer products.
CheckpointProduct& ProductAt(CheckpointFrame& frame,
                             base::quantity::ProductIndex index) {
  if (frame.products.size() <= index.Position()) {
    frame.products.resize(index.Position() + 1);
  }
  return frame.products.at(index.Position());
}

// Adds the values of `part` to `product`:
// - as the product's counts when `var` is kSamplesVar;
// - else as the product's var of that name. The var holds XYZ when the
//   part's umbra:value is kXyzValue.
// Returns why it cannot, when a part of counts has more than one channel.
std::expected<void, std::string> AddValues(std::string var,
                                           base::bridge::oiio::ExrReadPart part,
                                           CheckpointProduct& product) {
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
      .channels = base::quantity::ChannelCount(
          static_cast<std::uint32_t>(part.channels.size())),
      .value = xyz ? contract::product::FilmValue::kXyz
                   : contract::product::FilmValue::kAsShown,
      .means = std::move(part.pixels),
  });
  return {};
}

// Adds `part` to `frame`, with the figures of its product. The part holds
// one var of one product, or the product's counts. The file has `parts`
// parts. Returns why it cannot:
// - when the part lacks one of the product's figures;
// - when the part is of a product the file cannot hold.
// Each product has at least one part of its own, so its index is below
// `parts`. An index beyond that must not make room for billions of
// products.
std::expected<void, std::string> AddPart(base::bridge::oiio::ExrReadPart part,
                                         std::size_t parts,
                                         CheckpointFrame& frame) {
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
  CheckpointProduct& product = ProductAt(
      frame, base::quantity::ProductIndex(static_cast<std::uint32_t>(*index)));
  product.file = AttributeOf<std::string>(part, "umbra:file").value_or("");
  product.resolution = *resolution;
  product.data_origin = part.data_origin;
  product.data_size = part.data_size;
  product.samples_per_pixel =
      base::quantity::SampleCount(static_cast<std::uint32_t>(*samples));
  product.ranges = *ranges;
  return AddValues(*std::move(var), std::move(part), product);
}

// The identity of the run and the frame's textures, from the header of
// `part`, the first part. Returns why it cannot, when the header lacks one
// of them.
std::expected<StoredCheckpoint, std::string> RunOf(
    const base::bridge::oiio::ExrReadPart& part) {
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
      .build =
          {
              .version = *std::move(version),
              .commit =
                  AttributeOf<std::string>(part, "umbra:commit").value_or(""),
          },
      .scene = *std::move(scene),
      .settings = *std::move(settings),
      .layers = *std::move(layers),
  };
  stored.frame.files = *std::move(files);
  return stored;
}

// The size and modification time of the file at `path` now, as the
// checkpoint stamps a file. Both are 0 when the file cannot be read.
FileStamp StampOf(const std::string& path) {
  struct stat status{};
  if (stat(path.c_str(), &status) != 0) {
    return {.path = path, .bytes = {}, .modified = {}};
  }
  return {
      .path = path,
      .bytes =
          base::quantity::Bytes(static_cast<std::uint64_t>(status.st_size)),
      .modified = std::chrono::sys_time<std::chrono::nanoseconds>(
          std::chrono::seconds(status.st_mtim.tv_sec) +
          std::chrono::nanoseconds(status.st_mtim.tv_nsec)),
  };
}

// The refusal of a resume whose `what` changed. `what` was `was`, and is
// `now`.
Error Changed(std::string_view what, std::string_view was,
              std::string_view now) {
  return {ErrorCode::kInvalidArgument,
          std::format("{} changed: the checkpoint's run had {}, this one "
                      "has {}",
                      what, was.empty() ? "none" : was,
                      now.empty() ? "none" : now)};
}

// Checks that the layers of `now` are those of `stored`, each with the same
// digest. Fails as CheckSameRun does, naming the layer.
std::expected<void, Error> CheckLayers(const CheckpointIdentity& stored,
                                       const CheckpointIdentity& now) {
  for (const contract::provenance::LayerDigest& layer : stored.layers) {
    const auto found =
        std::ranges::find(now.layers, layer.identifier,
                          &contract::provenance::LayerDigest::identifier);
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
  for (const contract::provenance::LayerDigest& layer : now.layers) {
    if (!std::ranges::contains(
            stored.layers, layer.identifier,
            &contract::provenance::LayerDigest::identifier)) {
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
std::expected<void, Error> CheckFiles(std::span<const FileStamp> files) {
  for (const FileStamp& file : files) {
    const FileStamp now = StampOf(file.path);
    if (now.bytes != file.bytes || now.modified != file.modified) {
      // The exact counts tell two sizes apart that round to one text.
      return std::unexpected(
          Changed(std::format("the texture {}", file.path),
                  std::format("{} bytes, modified at {} ns", file.bytes.Value(),
                              file.modified.time_since_epoch().count()),
                  std::format("{} bytes, modified at {} ns", now.bytes.Value(),
                              now.modified.time_since_epoch().count())));
    }
  }
  return {};
}

}  // namespace

std::expected<StoredCheckpoint, Error> ReadCheckpoint(std::string_view path) {
  auto parts = base::bridge::oiio::ReadMultipartExr(path);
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
  stored->frame.time_code = TimeCodeOf(parts->front());
  for (base::bridge::oiio::ExrReadPart& part : *parts) {
    if (TimeCodeOf(part) != stored->frame.time_code) {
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
  // A checkpoint holds its build's commit abbreviated, and this build holds
  // its own in full. So both are compared abbreviated.
  const base::core::Build run_build = base::core::Abbreviated(run.build);
  const base::core::Build now_build = base::core::Abbreviated(now.build);
  if (run_build.version != now_build.version) {
    return std::unexpected(
        Changed("umbra's version", run_build.version, now_build.version));
  }
  if (run_build.commit != now_build.commit) {
    return std::unexpected(Changed("the commit umbra was built from",
                                   run_build.commit, now_build.commit));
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

std::expected<base::quantity::FrameIndex, Error> FirstFrameToRender(
    const StoredCheckpoint& stored, base::quantity::FrameCount count,
    const TimeCodeAt& time_code_at) {
  for (base::quantity::FrameIndex index; index.Position() < count.Value();
       ++index) {
    if (time_code_at(index) == stored.frame.time_code) {
      return index;
    }
  }
  return std::unexpected(
      Error(ErrorCode::kInvalidArgument,
            "the frame of its checkpoint is not among the frames to "
            "render: --frames or --step changed"));
}

}  // namespace umbra::coordinator::checkpoint
