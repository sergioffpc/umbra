// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The frames' files of the tests of `umbra denoise`: small OpenEXR images in
// the run directories of a settings' directory of a test's own
// (tests/coordinator/checkpoint/scratch_directory.h), with the layers and the
// attributes that a run writes.
//
// The channels are 32-bit floats, and not the 16-bit ones that a render may
// write. OpenImageIO would convert those on threads of its own, which
// ThreadSanitizer cannot see into, and would report races that are none.

#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/directory/run_directory.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::denoise {

// The width and the height of every frame of the tests.
inline constexpr std::array<std::int32_t, 2> kFrameSize = {4, 3};

// The value of the passes attribute of every frame of the tests.
inline constexpr std::int32_t kPasses = 64;

// The layers of a frame's file, by their names: each a layer of the color's
// channels, of the albedo's, of the normal's and of the depth's.
struct FrameLayers {
  // The layer of the color, R, G, B and A. Empty for none.
  std::string_view color = "color";
  // The layer of the albedo, R, G and B. Empty for none.
  std::string_view albedo = "albedo";
  // The layer of the normal, X, Y and Z. Empty for none.
  std::string_view normal = "normal";
  // The layer of the depth, Z. Empty for none.
  std::string_view depth = "depth";
  // Another layer of the color, R, G, B and A, such as umbraDenoise or
  // denoised. Empty for none.
  std::string_view other = {};
};

// Initializes OpenImageIO once for the process.
inline const std::expected<void, base::core::Error>& InitializeOnce() {
  static const std::expected<void, base::core::Error> kInitialized =
      base::bridge::oiio::Initialize();
  return kInitialized;
}

// The value of the channel `channel` of the layer at `layer` in the pixel
// `pixel` of the tests' frames, at `time_code`. Each channel of each pixel has
// its own value, and each frame its own.
inline float ValueOf(std::size_t layer, std::size_t pixel, std::size_t channel,
                     double time_code) {
  return (static_cast<float>(layer) * 0.25F) +
         (static_cast<float>(pixel) * 0.01F) +
         (static_cast<float>(channel) * 0.001F) +
         static_cast<float>(time_code * 0.1);
}

// The pixels of a layer of `channels` channels, at `layer` among the layers,
// at `time_code`.
inline std::vector<float> PixelsOf(std::size_t layer, std::size_t channels,
                                   double time_code) {
  const auto pixels = static_cast<std::size_t>(kFrameSize.at(0)) *
                      static_cast<std::size_t>(kFrameSize.at(1));
  std::vector<float> values;
  values.reserve(pixels * channels);
  for (std::size_t pixel = 0; pixel < pixels; ++pixel) {
    for (std::size_t channel = 0; channel < channels; ++channel) {
      values.push_back(ValueOf(layer, pixel, channel, time_code));
    }
  }
  return values;
}

// Writes a frame's file at `file`, at `time_code`, with `layers`. The file has
// the passes attribute kPasses, and the attribute umbra:denoiseDevice of value
// `denoise_device` unless it is empty.
inline void WriteFrame(const std::filesystem::path& file,
                       std::optional<double> time_code,
                       const FrameLayers& layers = {},
                       std::string_view denoise_device = {}) {
  static constexpr std::array<std::string_view, 4> kRgba{"R", "G", "B", "A"};
  static constexpr std::array<std::string_view, 3> kXyz{"X", "Y", "Z"};
  static constexpr std::array<std::string_view, 1> kZ{"Z"};
  const double when = time_code.value_or(0.0);
  const std::array<std::vector<float>, 5> pixels{
      PixelsOf(0, 4, when), PixelsOf(1, 3, when), PixelsOf(2, 3, when),
      PixelsOf(3, 1, when), PixelsOf(4, 4, when)};
  const std::array<std::string_view, 5> names{
      layers.color, layers.albedo, layers.normal, layers.depth, layers.other};
  const std::array<std::span<const std::string_view>, 5> channels{
      kRgba, std::span<const std::string_view>(kRgba).first(3), kXyz, kZ,
      kRgba};
  std::vector<base::bridge::oiio::ExrLayer> written;
  for (std::size_t index = 0; index < names.size(); ++index) {
    if (!names.at(index).empty()) {
      written.push_back({.name = names.at(index),
                         .channels = channels.at(index),
                         .format = base::bridge::oiio::ChannelFormat::kFloat,
                         .pixels = pixels.at(index)});
    }
  }
  std::vector<base::bridge::oiio::ExrAttribute> attributes{
      {.name = "umbra:passes", .value = kPasses}};
  if (!denoise_device.empty()) {
    attributes.push_back(
        {.name = "umbra:denoiseDevice", .value = denoise_device});
  }
  const auto result = base::bridge::oiio::WriteExr({
      .file = file.string(),
      .resolution = kFrameSize,
      .data_origin = {0, 0},
      .data_size = kFrameSize,
      .layers = written,
      .world_to_camera = {},
      .world_to_ndc = {},
      .pixel_aspect_ratio = 1.0F,
      .chromaticities = std::nullopt,
      .software = "umbra tests",
      .time_code = time_code.transform(
          [](double value) { return base::quantity::TimeCode(value); }),
      .frames_per_second = std::nullopt,
      .attributes = attributes,
  });
  ASSERT_TRUE(result.has_value()) << result.error().message();
}

// The run of the frames `first` to `last`, one apart, in the directory named
// after them below `settings`. The directory is made, and holds no checkpoint.
inline coordinator::directory::FoundRun RunOf(
    const std::filesystem::path& settings, double first, double last) {
  const coordinator::directory::RunFrames frames{
      .first = base::quantity::TimeCode(first),
      .last = base::quantity::TimeCode(last),
      .step = base::quantity::TimeCodeInterval(1.0),
  };
  const std::filesystem::path directory =
      settings / coordinator::directory::FramesName(frames);
  std::filesystem::create_directories(directory);
  return {.frames = frames, .directory = directory, .checkpoints = {}};
}

// The run of the default time below `settings`. The directory is made.
inline coordinator::directory::FoundRun DefaultRunOf(
    const std::filesystem::path& settings) {
  const std::filesystem::path directory =
      settings / coordinator::directory::kDefaultTimeName;
  std::filesystem::create_directories(directory);
  return {.frames = std::nullopt, .directory = directory, .checkpoints = {}};
}

// A product of the settings named `name`, with the vars of the color, the
// albedo, the normal and the depth, each named after its source. The vars
// whose names `without` lists are left out.
inline contract::product::PlannedProduct ProductOf(
    std::string_view path, std::string_view name,
    std::span<const std::string_view> without = {}) {
  using contract::product::RenderVarSource;
  contract::product::PlannedProduct product{
      .path = std::string(path), .name = std::string(name), .vars = {}};
  const std::array<std::pair<std::string_view, RenderVarSource>, 4> vars{{
      {"color", RenderVarSource::kColor},
      {"albedo", RenderVarSource::kAlbedo},
      {"normal", RenderVarSource::kNormal},
      {"depth", RenderVarSource::kDepth},
  }};
  for (const auto& [var, source] : vars) {
    if (std::ranges::find(without, var) == without.end()) {
      product.vars.push_back({.name = std::string(var), .source = source});
    }
  }
  return product;
}

}  // namespace umbra::denoise

UMBRA_ASSUME_NONNULL_END
