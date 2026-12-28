// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra reads a checkpoint back, compares its run with the run that starts
// now, and finds the frame to go on from. Why it compares them is in
// include/umbra/coordinator/checkpoint/resume.h. The file's layout is in
// include/umbra/coordinator/checkpoint/checkpoint_file.h.
//
// 1. Read every part of the file, with its header and its pixels, through the
//    OpenImageIO bridge.
// 2. Take the run's identity, the textures and the frame's time code from the
//    header of the first part. All the parts share them.
// 3. Add each part to the frame. Its header says which product it is of, and
//    whether it holds the counts or a var. The vars of a product keep the order
//    of their parts. Two kinds of part refuse the file:
//    - a part of another time code than the first, since a checkpoint holds one
//      frame;
//    - a part whose header lacks one of the figures of its product.
// 4. Compare the identity with the run's identity now. The order is the one in
//    which a user would look for the change: umbra, the scene, the settings,
//    the kind of device, the layers, the color configuration, then each texture
//    the file lists.
// 5. Look for the frame in progress among the frames to render, from the first
//    on.
//
// ReadCheckpointHeader leaves the pixels of step 1 out. A resumed run reads the
// header of every checkpoint before it renders, and the pixels of one only as
// its frame starts.
//
// ReadCheckpointKind takes one figure of step 2 alone, the kind of device, and
// reads no pixel.
//
// The file may be damaged, or not be umbra's at all. So the code refuses a
// header whose texts do not read as the layout says.

#include "umbra/coordinator/checkpoint/resume.h"

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/zone_passes.h"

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
#include "umbra/contract/metric/device_kind.h"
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

// The passes of `text`, as ZonePassesText writes them: one line per zone, its
// first image tile and its end, then its passes: "0 510: [0,4) [12,16)".
// Returns none when `text` does not read as such, or when its zones are empty,
// out of order or overlapping.
std::optional<contract::film::ZonePasses> ZonePassesOf(std::string_view text) {
  contract::film::ZonePasses passes;
  base::quantity::ImageTileIndex last_end;
  for (const std::string_view line : LinesOf(text)) {
    const std::size_t space = line.find(' ');
    const std::size_t colon = line.find(": ");
    if (space == std::string_view::npos || colon == std::string_view::npos ||
        colon < space) {
      return std::nullopt;
    }
    const auto first = NumberOf<std::uint32_t>(line.substr(0, space));
    const auto end =
        NumberOf<std::uint32_t>(line.substr(space + 1, colon - space - 1));
    const auto ranges = RangesOf(line.substr(colon + 2));
    if (!first.has_value() || !end.has_value() || !ranges.has_value() ||
        *end <= *first || base::quantity::ImageTileIndex(*first) < last_end ||
        ranges->ranges().empty()) {
      return std::nullopt;
    }
    last_end = base::quantity::ImageTileIndex(*end);
    passes.Add(
        {.first = base::quantity::ImageTileIndex(*first), .end = last_end},
        *ranges);
  }
  return passes;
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

// The color configuration of `text`: "<sha1>  <source>". Returns none when
// `text` does not read as such.
std::optional<contract::provenance::ColorConfig> ColorConfigOf(
    std::string_view text) {
  const std::size_t gap = text.find("  ");
  if (gap == std::string_view::npos) {
    return std::nullopt;
  }
  return contract::provenance::ColorConfig{
      .source = std::string(text.substr(gap + 2)),
      .sha1 = std::string(text.substr(0, gap)),
  };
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

// The 16 numbers of the matrix that the attribute `name` of `part` holds, as
// MatrixText writes them. Returns none when it is absent, or does not read as
// such.
std::optional<std::array<double, 16>> MatrixOf(
    const base::bridge::oiio::ExrReadPart& part, std::string_view name) {
  const std::string text =
      AttributeOf<std::string>(part, name).value_or(std::string());
  std::array<double, 16> rows{};
  std::size_t count = 0;
  for (const auto token : std::views::split(std::string_view(text), ' ')) {
    const auto number =
        NumberOf<double>(std::string_view(token.begin(), token.end()));
    if (!number.has_value() || count == rows.size()) {
      return std::nullopt;
    }
    rows.at(count) = *number;
    ++count;
  }
  return count == rows.size() ? std::optional(rows) : std::nullopt;
}

// How the camera of the product of `part` sees the frame, from its header. The
// default camera where the header does not say.
CheckpointView ViewOf(const base::bridge::oiio::ExrReadPart& part) {
  CheckpointView view;
  if (const auto rows = MatrixOf(part, "umbra:worldToCamera")) {
    view.world_to_camera =
        decltype(CheckpointView::world_to_camera)::FromRows(*rows);
  }
  if (const auto rows = MatrixOf(part, "umbra:worldToNDC")) {
    view.world_to_ndc = decltype(CheckpointView::world_to_ndc)::FromRows(*rows);
  }
  view.pixel_aspect_ratio =
      AttributeOf<double>(part, "umbra:pixelAspectRatio").value_or(1.0);
  return view;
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

// Adds `part` to `frame`, with the figures of its product. The part holds one
// var of one product, or the product's counts. Returns why it cannot, when the
// part lacks one of the product's figures, or is of a product the file cannot
// hold.
//
// The file has `parts` parts. Each product has at least one part of its own, so
// a product's index is below `parts`. In a damaged file, the index may be any
// number. The check keeps the frame from making room for billions of products.
std::expected<void, std::string> AddPart(base::bridge::oiio::ExrReadPart part,
                                         std::size_t parts,
                                         CheckpointFrame& frame) {
  const auto index = AttributeOf<std::int32_t>(part, "umbra:product");
  const auto samples = AttributeOf<std::int32_t>(part, "umbra:samplesPerPixel");
  const auto ranges = ZonePassesOf(
      AttributeOf<std::string>(part, "umbra:passRanges").value_or(""));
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
  product.view = ViewOf(part);
  return AddValues(*std::move(var), std::move(part), product);
}

// The kind of device of the run, from the umbra:deviceKind of `part`. It is
// none when the attribute is absent. Returns why it cannot be read, when it
// names no kind.
std::expected<std::optional<contract::metric::DeviceKind>, std::string> KindOf(
    const base::bridge::oiio::ExrReadPart& part) {
  const auto name = AttributeOf<std::string>(part, "umbra:deviceKind");
  if (!name.has_value()) {
    return std::nullopt;
  }
  const auto kind = contract::metric::DeviceKindOfName(*name);
  if (!kind.has_value()) {
    return std::unexpected(
        std::format("its header names an unknown kind of device, '{}'", *name));
  }
  return kind;
}

// The identity of the run and the frame's textures, from the header of
// `part`, the first part. Returns why it cannot, when the header lacks one
// of them. A header without a color configuration gives an empty one
// (include/umbra/coordinator/checkpoint/checkpoint_file.h).
std::expected<StoredCheckpoint, std::string> RunOf(
    const base::bridge::oiio::ExrReadPart& part) {
  auto layers =
      LayersOf(AttributeOf<std::string>(part, "umbra:layers").value_or(""));
  auto color_config = ColorConfigOf(
      AttributeOf<std::string>(part, "umbra:colorConfig").value_or("  "));
  auto files =
      FilesOf(AttributeOf<std::string>(part, "umbra:files").value_or(""));
  auto version = AttributeOf<std::string>(part, "umbra:version");
  auto scene = AttributeOf<std::string>(part, "umbra:scene");
  auto settings = AttributeOf<std::string>(part, "umbra:settings");
  if (!layers.has_value() || !color_config.has_value() || !files.has_value() ||
      !version.has_value() || !scene.has_value() || !settings.has_value()) {
    return std::unexpected("its header lacks the identity of its run");
  }
  const auto kind = KindOf(part);
  if (!kind.has_value()) {
    return std::unexpected(kind.error());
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
      .kind = *kind,
      .layers = *std::move(layers),
      .color_config = *std::move(color_config),
  };
  stored.frame.files = *std::move(files);
  return stored;
}

// The size and modification time of the file at `path` now, as the
// checkpoint stamps a file. Both are 0 when the system cannot reach the file.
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

// `config` as a refusal names it: where it was read from, and its digest. The
// digest tells two versions of one file apart. Without a configuration, the
// text is empty, so that Changed says "none".
std::string NamedConfig(const contract::provenance::ColorConfig& config) {
  return config.sha1.empty()
             ? std::string()
             : std::format("{} (SHA-1 {})", config.source, config.sha1);
}

// Checks that the color configuration of `now` is that of `stored`: the same
// digest, read from the same place. Fails as CheckSameRun does, naming both.
std::expected<void, Error> CheckColorConfig(const CheckpointIdentity& stored,
                                            const CheckpointIdentity& now) {
  if (stored.color_config != now.color_config) {
    return std::unexpected(Changed("the color configuration",
                                   NamedConfig(stored.color_config),
                                   NamedConfig(now.color_config)));
  }
  return {};
}

// `kind` as a refusal names it: "GPU devices". Empty for none, so that Changed
// says "none".
std::string NamedKind(std::optional<contract::metric::DeviceKind> kind) {
  return kind.has_value()
             ? std::format("{} devices",
                           contract::metric::DeviceKindLabel(*kind))
             : std::string();
}

// Checks that `now` renders on the kind of device of `stored`. Fails as
// CheckSameRun does, naming both kinds, and the option that asks for the kind
// of `stored`.
std::expected<void, Error> CheckKind(const CheckpointIdentity& stored,
                                     const CheckpointIdentity& now) {
  if (stored.kind == now.kind) {
    return {};
  }
  Error changed = Changed("the kind of device", NamedKind(stored.kind),
                          NamedKind(now.kind));
  if (!stored.kind.has_value()) {
    return std::unexpected(std::move(changed));
  }
  return std::unexpected(
      Error(changed.code(),
            std::format("{}; resume it with --devices=all,{}, or on other "
                        "devices of that kind",
                        changed.message(),
                        contract::metric::DeviceKindName(*stored.kind))));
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

// The checkpoint that the file at `path` holds, from its `parts` as the bridge
// read them, or its failure to. Fails as ReadCheckpoint does.
std::expected<StoredCheckpoint, Error> StoredIn(
    std::string_view path,
    std::expected<std::vector<base::bridge::oiio::ExrReadPart>, Error> parts) {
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

}  // namespace

std::expected<StoredCheckpoint, Error> ReadCheckpoint(std::string_view path) {
  return StoredIn(path, base::bridge::oiio::ReadMultipartExr(path));
}

std::expected<StoredCheckpoint, Error> ReadCheckpointHeader(
    std::string_view path) {
  return StoredIn(path, base::bridge::oiio::ReadMultipartHeaders(path));
}

std::expected<std::optional<contract::metric::DeviceKind>, Error>
ReadCheckpointKind(std::string_view path) {
  const auto part = base::bridge::oiio::ReadFirstPartHeader(path);
  if (!part.has_value()) {
    return std::unexpected(part.error());
  }
  return KindOf(*part).transform_error([path](const std::string& reason) {
    return NotACheckpoint(path, reason);
  });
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
  return CheckKind(run, now)
      .and_then([&run, &now] { return CheckLayers(run, now); })
      .and_then([&run, &now] { return CheckColorConfig(run, now); })
      .and_then([&stored] { return CheckFiles(stored.frame.files); });
}

std::expected<base::quantity::FrameIndex, Error> FrameOfCheckpoint(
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
