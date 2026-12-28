// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra writes a checkpoint file. The layout of the file is in
// include/umbra/coordinator/checkpoint/checkpoint_file.h.
//
// 1. Write the texts of the header that every part shares: the program, its
//    commit, the layers, the color configuration and the textures.
// 2. List the parts. Each product gives one for its counts, then one per var.
//    Each holds its name, its product's passes and resolution as text, and a
//    view of its numbers in the frame. No pixel is copied here.
// 3. Give each part its channels and its attributes.
// 4. Give every part the one display window that they share.
// 5. Write the parts through the OpenImageIO bridge. The bridge writes them
//    into a temporary file, and renames it over the last checkpoint. It returns
//    once the disk has the new one.

#include "umbra/coordinator/checkpoint/checkpoint_file.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/product/film_value.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"

namespace umbra::coordinator::checkpoint {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The names of a var's channels in the checkpoint. A var takes the first names
// it needs, so a depth is stored as "R". When umbra reads a checkpoint back, it
// uses only the order of the channels. OpenEXR sorts channels by name, but
// OpenImageIO gives R, G, B and A in this order again.
constexpr std::array<std::string_view, 4> kChannelNames = {
    "R",
    "G",
    "B",
    "A",
};

// `ranges` as half-open ranges: "[0,4) [12,16)".
std::string RangesText(const contract::film::PassRanges& ranges) {
  std::string text;
  for (const contract::film::PassBatch& range : ranges.ranges()) {
    text += std::format("{}[{},{})", text.empty() ? "" : " ", range.first,
                        range.end);
  }
  return text;
}

// `passes` as one line per zone: its first image tile and its end, then its
// ranges as RangesText writes them: "0 510: [0,4) [12,16)".
std::string ZonePassesText(const contract::film::ZonePasses& passes) {
  std::string text;
  for (const contract::film::ZoneRanges& held : passes.zones()) {
    text +=
        std::format("{}{} {}: {}", text.empty() ? "" : "\n", held.zone.first,
                    held.zone.end, RangesText(held.ranges));
  }
  return text;
}

// `resolution` as its width and height: "1920 1080".
std::string ResolutionText(const std::array<std::int32_t, 2>& resolution) {
  return std::format("{} {}", resolution.at(0), resolution.at(1));
}

// The display window every part of the checkpoint of `frame` shares: the widest
// width and the tallest height among its products
// (include/umbra/coordinator/checkpoint/checkpoint_file.h).
std::array<std::int32_t, 2> SharedResolution(const CheckpointFrame& frame) {
  std::array<std::int32_t, 2> shared{0, 0};
  for (const CheckpointProduct& product : frame.products) {
    shared.at(0) = std::max(shared.at(0), product.resolution.at(0));
    shared.at(1) = std::max(shared.at(1), product.resolution.at(1));
  }
  return shared;
}

// The 16 numbers of a matrix, `rows`, with a space between two. Each has the
// digits that give the same double back.
std::string MatrixText(const std::array<double, 16>& rows) {
  std::string text;
  for (const double number : rows) {
    text += std::format("{}{}", text.empty() ? "" : " ", number);
  }
  return text;
}

// The layers of `identity`, one line each: the layer's SHA-1, two spaces,
// and its identifier.
std::string LayersText(const CheckpointIdentity& identity) {
  std::string text;
  for (const contract::provenance::LayerDigest& layer : identity.layers) {
    text += std::format("{}  {}\n", layer.sha1, layer.identifier);
  }
  return text;
}

// The color configuration of `identity`: its SHA-1, two spaces, and where it
// was read from.
std::string ColorConfigText(const CheckpointIdentity& identity) {
  return std::format("{}  {}", identity.color_config.sha1,
                     identity.color_config.source);
}

// The texture files of `frame`, one line each: size, modification time
// and path.
std::string FilesText(const CheckpointFrame& frame) {
  std::string text;
  for (const FileStamp& file : frame.files) {
    text += std::format("{} {} {}\n", file.bytes.Value(),
                        file.modified.time_since_epoch().count(), file.path);
  }
  return text;
}

// A count as an OpenEXR int. An int holds every count a render reaches.
std::int32_t IntOf(std::uint64_t count) {
  UMBRA_ASSERT(std::in_range<std::int32_t>(count),
               "a film counts at most 2^24 samples per pixel, which no "
               "product's passes exceed, and a frame has far fewer products");
  return static_cast<std::int32_t>(count);
}

// The texts of a checkpoint's headers that every part shares.
struct RunTexts {
  std::string software;
  // The commit of the run's build, abbreviated
  // (include/umbra/base/core/build.h).
  std::string commit;
  std::string layers;
  std::string color_config;
  std::string files;
};

// The texts that every part of the checkpoint of `frame` shares. `identity` is
// the run.
RunTexts RunTextsOf(const CheckpointIdentity& identity,
                    const CheckpointFrame& frame) {
  return {
      .software = std::format("umbra {}", identity.build.version),
      .commit = base::core::Abbreviated(identity.build).commit,
      .layers = LayersText(identity),
      .color_config = ColorConfigText(identity),
      .files = FilesText(frame),
  };
}

// What one part holds: a product's var, or its counts, with the texts of
// the part's header.
struct PartVar {
  // The frame, the product and the product's index.
  const CheckpointFrame* frame;
  const CheckpointProduct* product;
  std::size_t index;
  // The var's name, or kSamplesVar for the counts. Then the var's channels,
  // what its values are, and the values, viewed in the product.
  std::string_view var;
  std::uint32_t channels;
  contract::product::FilmValue value;
  std::span<const float> pixels;
  // "<product>/<var>".
  std::string name;
  // The product's passes, as ZonePassesText gives them.
  std::string ranges;
  // The product's resolution, as ResolutionText gives it.
  std::string resolution;
  // The matrices of the product's camera, as MatrixText gives them.
  std::string world_to_camera;
  std::string world_to_ndc;
};

// The attributes that say which run the header is of: `identity`, and the texts
// of `run`. They view both, which outlive them.
std::vector<base::bridge::oiio::ExrAttribute> IdentityAttributes(
    const CheckpointIdentity& identity UMBRA_LIFETIMEBOUND,
    const RunTexts& run UMBRA_LIFETIMEBOUND) {
  std::vector<base::bridge::oiio::ExrAttribute> attributes = {
      {.name = "software", .value = run.software},
      {.name = "umbra:version", .value = identity.build.version},
      {.name = "umbra:commit", .value = run.commit},
      {.name = "umbra:scene", .value = identity.scene},
      {.name = "umbra:settings", .value = identity.settings},
      {.name = "umbra:layers", .value = run.layers},
      {.name = "umbra:colorConfig", .value = run.color_config},
      {.name = "umbra:files", .value = run.files},
  };
  if (identity.kind.has_value()) {
    attributes.push_back({
        .name = "umbra:deviceKind",
        .value = contract::metric::DeviceKindName(*identity.kind),
    });
  }
  return attributes;
}

// The attributes of the header of `part`. `identity` is the run, and `run`
// holds the texts every part shares. The attributes view the texts, which
// outlive them.
std::vector<base::bridge::oiio::ExrAttribute> AttributesOf(
    const PartVar& part UMBRA_LIFETIMEBOUND,
    const CheckpointIdentity& identity UMBRA_LIFETIMEBOUND,
    const RunTexts& run UMBRA_LIFETIMEBOUND) {
  const CheckpointProduct& product = *part.product;
  std::vector<base::bridge::oiio::ExrAttribute> attributes;
  if (part.frame->time_code.has_value()) {
    attributes.push_back(
        {.name = "umbra:frame", .value = part.frame->time_code->Value()});
  }
  attributes.push_back({.name = "umbra:product", .value = IntOf(part.index)});
  if (!product.file.empty()) {
    attributes.push_back({.name = "umbra:file", .value = product.file});
  }
  attributes.push_back({.name = "umbra:var", .value = part.var});
  if (part.value == contract::product::FilmValue::kXyz) {
    attributes.push_back({.name = "umbra:value", .value = kXyzValue});
  }
  attributes.push_back({.name = "umbra:resolution", .value = part.resolution});
  attributes.push_back({
      .name = "umbra:samplesPerPixel",
      .value = IntOf(product.samples_per_pixel.Value()),
  });
  attributes.push_back({
      .name = "umbra:passes",
      .value = IntOf(LeastPassesOf(product).Value()),
  });
  attributes.push_back({.name = "umbra:passRanges", .value = part.ranges});
  attributes.push_back(
      {.name = "umbra:worldToCamera", .value = part.world_to_camera});
  attributes.push_back(
      {.name = "umbra:worldToNDC", .value = part.world_to_ndc});
  attributes.push_back({
      .name = "umbra:pixelAspectRatio",
      .value = product.view.pixel_aspect_ratio,
  });
  attributes.append_range(IdentityAttributes(identity, run));
  return attributes;
}

// The counts and vars of the products of `frame`, one per part. Each
// product's counts come first. Each part has its name and the text of its
// product's passes.
std::vector<PartVar> PartVarsOf(
    const CheckpointFrame& frame UMBRA_LIFETIMEBOUND) {
  std::vector<PartVar> vars;
  for (std::size_t index = 0; index < frame.products.size(); ++index) {
    const CheckpointProduct& product = frame.products.at(index);
    const auto add = [&](std::string_view var,
                         base::quantity::ChannelCount channels,
                         contract::product::FilmValue value,
                         std::span<const float> pixels) {
      vars.push_back({
          .frame = &frame,
          .product = &product,
          .index = index,
          .var = var,
          .channels = channels.Value(),
          .value = value,
          .pixels = pixels,
          .name = std::format("{}/{}", index, var),
          .ranges = ZonePassesText(product.ranges),
          .resolution = ResolutionText(product.resolution),
          .world_to_camera = MatrixText(product.view.world_to_camera.Rows()),
          .world_to_ndc = MatrixText(product.view.world_to_ndc.Rows()),
      });
    };
    add(kSamplesVar, base::quantity::ChannelCount(1),
        contract::product::FilmValue::kAsShown, product.samples);
    for (const CheckpointVar& var : product.vars) {
      add(var.name, var.channels, var.value, var.means);
    }
  }
  return vars;
}

// The layer of `part`'s var: its channels as float32, and its means or the
// counts.
base::bridge::oiio::ExrLayer LayerOf(const PartVar& part UMBRA_LIFETIMEBOUND) {
  return {
      .name = part.var,
      .channels = std::span(kChannelNames)
                      .first(std::min<std::size_t>(part.channels,
                                                   kChannelNames.size())),
      .format = base::bridge::oiio::ChannelFormat::kFloat,
      .pixels = part.pixels,
  };
}

}  // namespace

base::quantity::PassCount LeastPassesOf(const CheckpointProduct& product) {
  const contract::product::PixelWindow window{
      .first = base::math::Point2i<base::math::Raster>(0, 0),
      .end = base::math::Point2i<base::math::Raster>(product.data_size.at(0),
                                                     product.data_size.at(1)),
  };
  return contract::film::LeastPasses(product.ranges,
                                     contract::product::WholeImageOf(window));
}

std::string CanonicalScenePath(std::string_view path) {
  std::error_code error;
  const std::filesystem::path canonical =
      std::filesystem::weakly_canonical(std::filesystem::path(path), error);
  return error ? std::string(path) : canonical.string();
}

std::expected<base::bridge::oiio::ExrWritten, Error> WriteCheckpoint(
    std::string_view path, const CheckpointIdentity& identity,
    const CheckpointFrame& frame) {
  const RunTexts run = RunTextsOf(identity, frame);
  // The vectors below view one another: a layer views its var, and a part views
  // its layer and its attributes. A vector that grows may move its elements,
  // and a view of them would then point at freed memory. So each vector is
  // whole before the next one views it.
  const std::vector<PartVar> vars = PartVarsOf(frame);
  if (vars.empty()) {
    return std::unexpected(Error(
        ErrorCode::kInternal,
        std::format("{}: the frame in progress has no var to keep", path)));
  }
  std::vector<base::bridge::oiio::ExrLayer> layers;
  std::vector<std::vector<base::bridge::oiio::ExrAttribute>> headers;
  layers.reserve(vars.size());
  headers.reserve(vars.size());
  for (const PartVar& part : vars) {
    layers.push_back(LayerOf(part));
    headers.push_back(AttributesOf(part, identity, run));
  }
  const std::array<std::int32_t, 2> resolution = SharedResolution(frame);
  std::vector<base::bridge::oiio::ExrPart> parts;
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
  return base::bridge::oiio::WriteMultipartExr(path, parts);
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

}  // namespace umbra::coordinator::checkpoint
