// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how the OpenImageIO bridge adds a layer to an OpenEXR file that
// exists (AddExrLayer in include/umbra/base/bridge/oiio/oiio.h, built in
// src/base/bridge/oiio/add_layer.cc). Each test
// writes a small file of its own. AddExrLayer is right when:
// - every other channel keeps its value and its format, and every other
//   attribute its value, and the new attributes are set over the old ones;
// - a layer of the same name is replaced;
// - a check that fails leaves the file as it was, and no temporary file;
// - it refuses a file that is not there, a file of two parts, and a layer of
//   the wrong size.
//
// The channels are 32-bit floats, and not the 16-bit ones that a render may
// write. OpenImageIO would convert those on threads of its own, which
// ThreadSanitizer cannot see into, and would report races that are none.

#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>
#include <vector>

#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"

namespace umbra::base::bridge::oiio {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The width and the height of every file of the tests.
constexpr std::array<std::int32_t, 2> kSize = {2, 2};

// The R, G and B channels.
constexpr std::array<std::string_view, 3> kRgb = {"R", "G", "B"};

// The Z channel.
constexpr std::array<std::string_view, 1> kZ = {"Z"};

// The color of the files, three values per pixel.
const std::vector<float> kColor = {0.5F,  0.25F, 1.0F,  2.0F, 4.0F,   8.0F,
                                   0.75F, 0.0F,  16.0F, 1.5F, 0.125F, 3.0F};

// The depth of the files, one value per pixel.
const std::vector<float> kDepth = {1.1F, 2.2F, 3.3F, 4.4F};

// Initializes OpenImageIO once for the process.
const std::expected<void, Error>& InitializeOnce() {
  static const std::expected<void, Error> kInitialized = Initialize();
  return kInitialized;
}

// Tests with a directory of their own, removed with them.
class AddExrLayerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto& initialized = InitializeOnce();
    ASSERT_TRUE(initialized.has_value()) << initialized.error().message();
    static std::atomic<int> count = 0;
    directory_ = std::filesystem::path(::testing::TempDir()) /
                 std::format("umbra_oiio_{}_{}", ::getpid(), count++);
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
    std::filesystem::create_directories(directory_, error);
    ASSERT_EQ(error, std::error_code()) << error.message();
  }

  void TearDown() override {
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
  }

  // Writes a file of a color and a depth, at time code 12, with
  // the attributes umbra:passes 64 and umbra:note "first". Returns its path.
  [[nodiscard]] std::string WriteFile() const {
    const std::string file = (directory_ / "beauty.exr").string();
    const std::array<ExrLayer, 2> layers{{
        {.name = "color",
         .channels = kRgb,
         .format = ChannelFormat::kFloat,
         .pixels = kColor},
        {.name = "depth",
         .channels = kZ,
         .format = ChannelFormat::kFloat,
         .pixels = kDepth},
    }};
    const std::array<ExrAttribute, 2> attributes{{
        {.name = "umbra:passes", .value = std::int32_t{64}},
        {.name = "umbra:note", .value = std::string_view("first")},
    }};
    const auto written = WriteExr({
        .file = file,
        .resolution = kSize,
        .data_origin = {0, 0},
        .data_size = kSize,
        .layers = layers,
        .world_to_camera = {},
        .world_to_ndc = {},
        .pixel_aspect_ratio = 1.0F,
        .chromaticities = std::nullopt,
        .software = "umbra tests",
        .time_code = quantity::TimeCode(12.0),
        .frames_per_second = std::nullopt,
        .attributes = attributes,
    });
    EXPECT_TRUE(written.has_value()) << written.error().message();
    return file;
  }

  // The directory of the test.
  [[nodiscard]] const std::filesystem::path& directory() const {
    return directory_;
  }

 private:
  // See directory().
  std::filesystem::path directory_;
};

// The value of the attribute `name` of `file`, if it has it.
std::optional<
    std::variant<std::string, std::int32_t, double, std::vector<float>>>
AttributeOf(std::string_view file, std::string_view name) {
  const auto header = ReadFirstPartHeader(file);
  EXPECT_TRUE(header.has_value()) << header.error().message();
  for (const ExrReadAttribute& attribute :
       header.value_or(ExrReadPart{}).attributes) {
    if (attribute.name == name) {
      return attribute.value;
    }
  }
  return std::nullopt;
}

// The layer `name` of `file`'s header, if it has it.
std::optional<ExrHeaderLayer> LayerOf(std::string_view file,
                                      std::string_view name) {
  const auto header = ReadExrHeader(file);
  EXPECT_TRUE(header.has_value()) << header.error().message();
  for (const ExrHeaderLayer& layer : header.value_or(ExrHeader{}).layers) {
    if (layer.name == name) {
      return layer;
    }
  }
  return std::nullopt;
}

// The new layer and attribute go in. The color and the depth stay floats, and
// keep their values, as do the frame and the old attribute.
// The attribute of the same name takes the new value.
TEST_F(AddExrLayerTest, AddsALayerAndKeepsTheRest) {
  const std::string file = WriteFile();
  const std::vector<float> added(12, 0.5F);
  const std::array<ExrAttribute, 2> attributes{{
      {.name = "umbra:denoiseDevice", .value = std::string_view("cpu")},
      {.name = "umbra:note", .value = std::string_view("second")},
  }};

  const auto written = AddExrLayer({
      .file = file,
      .layer = {.name = "umbraDenoise",
                .channels = kRgb,
                .format = ChannelFormat::kFloat,
                .pixels = added},
      .attributes = attributes,
      .check = {},
  });

  ASSERT_TRUE(written.has_value()) << written.error().message();
  EXPECT_EQ(written->channels, 7U);
  EXPECT_EQ(ReadExrRgb(file, "color"), kColor);
  EXPECT_EQ(ReadExrLayer(file, "depth", kZ), kDepth);
  EXPECT_EQ(ReadExrRgb(file, "umbraDenoise"), added);
  EXPECT_EQ(LayerOf(file, "color").value_or(ExrHeaderLayer{}).format,
            ChannelFormat::kFloat);
  EXPECT_EQ(LayerOf(file, "depth").value_or(ExrHeaderLayer{}).format,
            ChannelFormat::kFloat);
  EXPECT_EQ(AttributeOf(file, "umbra:passes"),
            (decltype(AttributeOf(file, ""))(std::int32_t{64})));
  EXPECT_EQ(AttributeOf(file, "umbra:note"),
            (decltype(AttributeOf(file, ""))(std::string("second"))));
  EXPECT_EQ(AttributeOf(file, "umbra:denoiseDevice"),
            (decltype(AttributeOf(file, ""))(std::string("cpu"))));
  EXPECT_EQ(ReadExrHeader(file).value_or(ExrHeader{}).time_code,
            quantity::TimeCode(12.0));
  EXPECT_FALSE(std::filesystem::exists(file + ".tmp"));
}

// A layer of the name of one in the file replaces it, channels and all: the
// color of three channels becomes one of one.
TEST_F(AddExrLayerTest, ReplacesALayerOfTheSameName) {
  const std::string file = WriteFile();

  const auto written = AddExrLayer({
      .file = file,
      .layer = {.name = "color",
                .channels = kZ,
                .format = ChannelFormat::kFloat,
                .pixels = kDepth},
      .attributes = {},
      .check = {},
  });

  ASSERT_TRUE(written.has_value()) << written.error().message();
  EXPECT_EQ(LayerOf(file, "color").value_or(ExrHeaderLayer{}).channels,
            (std::vector<std::string>{"Z"}));
  EXPECT_EQ(ReadExrLayer(file, "color", kZ), kDepth);
}

// A check that fails stops the replace: the file keeps its layers, and no
// temporary file is left. The check's error comes back.
TEST_F(AddExrLayerTest, ACheckThatFailsKeepsTheFile) {
  const std::string file = WriteFile();
  const std::vector<float> added(12, 0.5F);

  const auto written = AddExrLayer({
      .file = file,
      .layer = {.name = "umbraDenoise",
                .channels = kRgb,
                .format = ChannelFormat::kFloat,
                .pixels = added},
      .attributes = {},
      .check =
          [] {
            return std::expected<void, Error>(std::unexpected(
                Error(ErrorCode::kFailedPrecondition, "it changed")));
          },
  });

  ASSERT_FALSE(written.has_value());
  EXPECT_EQ(written.error().code(), ErrorCode::kFailedPrecondition);
  EXPECT_EQ(LayerOf(file, "umbraDenoise"), std::nullopt);
  EXPECT_FALSE(std::filesystem::exists(file + ".tmp"));
}

// A file that is not there, a file of two parts and a layer of the wrong size
// are refused, each with its own code.
TEST_F(AddExrLayerTest, RefusesWhatItCannotAddTo) {
  const std::string file = WriteFile();
  const std::string parts = (directory() / "checkpoint").string();
  const std::array<ExrLayer, 1> layers{{{.name = "a",
                                         .channels = kZ,
                                         .format = ChannelFormat::kFloat,
                                         .pixels = kDepth}}};
  const std::array<ExrPart, 2> two{{
      {.name = "one",
       .resolution = kSize,
       .data_origin = {0, 0},
       .data_size = kSize,
       .layers = layers,
       .attributes = {}},
      {.name = "two",
       .resolution = kSize,
       .data_origin = {0, 0},
       .data_size = kSize,
       .layers = layers,
       .attributes = {}},
  }};
  ASSERT_TRUE(WriteMultipartExr(parts, two).has_value());
  const ExrLayer short_layer{.name = "short",
                             .channels = kRgb,
                             .format = ChannelFormat::kFloat,
                             .pixels = kDepth};
  const auto add = [&short_layer](std::string_view path) {
    return AddExrLayer(
        {.file = path, .layer = short_layer, .attributes = {}, .check = {}});
  };

  const auto missing = add((directory() / "missing.exr").string());
  const auto multipart = add(parts);
  const auto wrong_size = add(file);

  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code(), ErrorCode::kNotFound);
  ASSERT_FALSE(multipart.has_value());
  EXPECT_EQ(multipart.error().code(), ErrorCode::kInvalidArgument);
  ASSERT_FALSE(wrong_size.has_value());
  EXPECT_EQ(wrong_size.error().code(), ErrorCode::kInternal);
}

}  // namespace
}  // namespace umbra::base::bridge::oiio
