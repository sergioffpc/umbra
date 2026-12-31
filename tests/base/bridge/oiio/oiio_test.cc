// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how the OpenImageIO bridge reads some channels of a layer
// (ReadExrLayer in include/umbra/base/bridge/oiio/oiio.h), and the format of
// each layer in a file's header. Each test writes a small file of its own.
// They are right when:
// - the channels come in the order asked, whatever the order of the file;
// - a channel that the layer lacks, or a file that is not there, is refused;
// - the header gives each layer its format, and the attributes of the file.
//
// The channels are 32-bit floats, and not the 16-bit ones that a render may
// write. OpenImageIO would convert those on threads of its own, which
// ThreadSanitizer cannot see into, and would report races that are none.

#include "umbra/base/bridge/oiio/oiio.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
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
#include <vector>

#include "umbra/base/core/error.h"

namespace umbra::base::bridge::oiio {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The width and the height of every file of the tests.
constexpr std::array<std::int32_t, 2> kSize = {2, 1};

// The R, G and B channels.
constexpr std::array<std::string_view, 3> kRgb = {"R", "G", "B"};

// The color of the files, three values per pixel: R, G and B.
const std::vector<float> kColor = {1.0F, 2.0F, 3.0F, 4.0F, 5.0F, 6.0F};

// Initializes OpenImageIO once for the process.
const std::expected<void, Error>& InitializeOnce() {
  static const std::expected<void, Error> kInitialized = Initialize();
  return kInitialized;
}

// Tests with a directory of their own, removed with them.
class ReadExrLayerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto& initialized = InitializeOnce();
    ASSERT_TRUE(initialized.has_value()) << initialized.error().message();
    static std::atomic<int> count = 0;
    directory_ = std::filesystem::path(::testing::TempDir()) /
                 std::format("umbra_oiio_read_{}_{}", ::getpid(), count++);
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
    std::filesystem::create_directories(directory_, error);
    ASSERT_EQ(error, std::error_code()) << error.message();
  }

  void TearDown() override {
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
  }

  // Writes a file of the layer "color", of R, G and B, with `attributes`.
  // Returns its path.
  [[nodiscard]] std::string WriteFile(
      std::span<const ExrAttribute> attributes = {}) const {
    const std::string file = (directory_ / "beauty.exr").string();
    const std::array<ExrLayer, 1> layers{{
        {
            .name = "color",
            .channels = kRgb,
            .format = ChannelFormat::kFloat,
            .pixels = kColor,
        },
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
        .time_code = std::nullopt,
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

// B and R, asked in that order, come in that order for each pixel.
TEST_F(ReadExrLayerTest, GivesTheChannelsInTheOrderAsked) {
  const std::string file = WriteFile();
  const std::array<std::string_view, 2> blue_red = {"B", "R"};

  const auto read = ReadExrLayer(file, "color", blue_red);

  ASSERT_TRUE(read.has_value()) << read.error().message();
  EXPECT_EQ(*read, (std::vector<float>{3.0F, 1.0F, 6.0F, 4.0F}));
}

// A channel that the layer lacks, and a file that is not there, are refused.
TEST_F(ReadExrLayerTest, RefusesAChannelThatTheLayerLacks) {
  const std::string file = WriteFile();
  const std::array<std::string_view, 1> alpha = {"A"};

  const auto lacking = ReadExrLayer(file, "color", alpha);
  const auto missing =
      ReadExrLayer((directory() / "none.exr").string(), "color", kRgb);

  ASSERT_FALSE(lacking.has_value());
  EXPECT_EQ(lacking.error().code(), ErrorCode::kInvalidArgument);
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code(), ErrorCode::kUnavailable);
}

// The header gives the layer of floats the format kFloat.
TEST_F(ReadExrLayerTest, TheHeaderGivesEachLayerItsFormat) {
  const std::string file = WriteFile();

  const auto header = ReadExrHeader(file);

  ASSERT_TRUE(header.has_value()) << header.error().message();
  const auto layer =
      std::ranges::find(header->layers, "color", &ExrHeaderLayer::name);
  ASSERT_NE(layer, header->layers.end());
  EXPECT_EQ(layer->format, ChannelFormat::kFloat);
}

// The header gives the file's attributes, a string among them, with its value.
TEST_F(ReadExrLayerTest, TheHeaderGivesTheAttributes) {
  const std::array attributes{ExrAttribute{.name = "umbra:denoiseDevice",
                                           .value = std::string_view("gpu")}};
  const std::string file = WriteFile(attributes);

  const auto header = ReadExrHeader(file);

  ASSERT_TRUE(header.has_value()) << header.error().message();
  const auto attribute = std::ranges::find(
      header->attributes, "umbra:denoiseDevice", &ExrReadAttribute::name);
  ASSERT_NE(attribute, header->attributes.end());
  EXPECT_EQ(attribute->value, (decltype(attribute->value)(std::string("gpu"))));
}

}  // namespace
}  // namespace umbra::base::bridge::oiio
