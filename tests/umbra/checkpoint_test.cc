// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the checkpoint file (apps/umbra/checkpoint.h): what
// WriteCheckpoint writes, ReadCheckpoint reads back. A checkpoint is one
// multipart OpenEXR file, and OpenEXR requires every part of one file to
// share its display window; the products of a run may each have a
// resolution of their own, so every part shares one display window, the
// largest, and keeps its product's resolution in umbra:resolution.
//
// The test builds the file's code alone, without the render delegate, which
// only the thread that writes checkpoints while a run renders reaches into
// (checkpoint_thread.h).

#include "checkpoint.h"

#include <OpenImageIO/imageio.h>
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "resume.h"
#include "umbra/core/error.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/device/device.h"
#include "umbra/ext/oiio/oiio.h"

namespace umbra::umbra {
namespace {

// A file of its own in the test's temporary directory, removed with it.
class CheckpointTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // As umbra does at startup.
    ASSERT_TRUE(ext::oiio::Initialize().has_value());
    // And on one thread: OpenImageIO's own thread pool synchronizes inside
    // its library, which ThreadSanitizer does not instrument, and a
    // sanitized run that reads on it can hang. One thread reads the same
    // file.
    OIIO::attribute("threads", 1);
    directory_ =
        std::filesystem::path(::testing::TempDir()) /
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    std::filesystem::create_directories(directory_);
  }
  void TearDown() override { std::filesystem::remove_all(directory_); }

  // The checkpoint's path.
  [[nodiscard]] std::string Path() const {
    return (directory_ / "checkpoint").string();
  }

 private:
  std::filesystem::path directory_;
};

// A product of `width` × `height` pixels, all rendered, of one var of
// three channels whose values are `value`, holding passes [0, 4) of 8.
delegate::CheckpointProduct ProductOf(std::int32_t width, std::int32_t height,
                                      float value) {
  return {
      .file = "image.exr",
      .resolution = {width, height},
      .data_origin = {0, 0},
      .data_size = {width, height},
      .samples_per_pixel = 8,
      .ranges = device::PassRanges{{.first = 0, .end = 4}},
      .vars =
          {
              {
                  .name = "color",
                  .channels = 3,
                  .means = std::vector<float>(
                      static_cast<std::size_t>(width) *
                          static_cast<std::size_t>(height) * 3,
                      value),
              },
          },
  };
}

// The run a checkpoint belongs to.
CheckpointIdentity Identity() {
  return {
      .umbra = "0.0.0",
      .commit = "",
      .scene = "scene.usda",
      .settings = "/Render/Settings",
      .layers = {},
  };
}

TEST_F(CheckpointTest, KeepsTheResolutionOfEachProduct) {
  delegate::CheckpointFrame frame;
  frame.products = {ProductOf(4, 2, 0.25F), ProductOf(2, 3, 0.75F)};

  ASSERT_TRUE(WriteCheckpoint(Path(), Identity(), frame).has_value());
  const auto stored = ReadCheckpoint(Path());

  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  const std::vector<delegate::CheckpointProduct>& products =
      stored.value().frame.products;
  ASSERT_EQ(products.size(), 2U);
  for (std::size_t index = 0; index < products.size(); ++index) {
    const delegate::CheckpointProduct& written = frame.products.at(index);
    const delegate::CheckpointProduct& read = products.at(index);
    EXPECT_EQ(read.resolution, written.resolution) << "product " << index;
    EXPECT_EQ(read.data_origin, written.data_origin) << "product " << index;
    EXPECT_EQ(read.data_size, written.data_size) << "product " << index;
    ASSERT_EQ(read.vars.size(), 1U);
    EXPECT_EQ(read.vars.front().means, written.vars.front().means)
        << "product " << index;
  }
}

TEST_F(CheckpointTest, SharesTheLargestDisplayWindowAcrossItsParts) {
  delegate::CheckpointFrame frame;
  frame.products = {ProductOf(4, 2, 0.25F), ProductOf(2, 3, 0.75F)};

  ASSERT_TRUE(WriteCheckpoint(Path(), Identity(), frame).has_value());
  const auto parts = ext::oiio::ReadMultipartExr(Path());

  ASSERT_TRUE(parts.has_value());
  ASSERT_EQ(parts.value().size(), 2U);
  for (const ext::oiio::ExrReadPart& part : parts.value()) {
    // The widest width and the tallest height.
    EXPECT_EQ(part.resolution, (std::array<std::int32_t, 2>{4, 3}))
        << part.name;
  }
}

// A checkpoint written before umbra:resolution: each part's display window
// is its product's resolution, so only products of one resolution.
TEST_F(CheckpointTest, ReadsTheResolutionOfAnOlderCheckpointFromItsWindow) {
  const std::vector<float> means(std::size_t{6} * 4 * 3, 0.5F);
  const std::array<std::string_view, 3> channels{"R", "G", "B"};
  const std::array<ext::oiio::ExrLayer, 1> layers{
      {
          {
              .name = "color",
              .channels = channels,
              .format = ext::oiio::ChannelFormat::kFloat,
              .pixels = means,
          },
      },
  };
  const std::array<ext::oiio::ExrAttribute, 8> attributes{
      {
          {.name = "umbra:product", .value = std::int32_t{0}},
          {.name = "umbra:var", .value = std::string_view("color")},
          {.name = "umbra:samplesPerPixel", .value = std::int32_t{8}},
          {.name = "umbra:passRanges", .value = std::string_view("[0,4)")},
          {.name = "umbra:version", .value = std::string_view("0.0.0")},
          {.name = "umbra:scene", .value = std::string_view("scene.usda")},
          {
              .name = "umbra:settings",
              .value = std::string_view("/Render/Settings"),
          },
          {.name = "umbra:layers", .value = std::string_view("")},
      },
  };
  const std::array<ext::oiio::ExrPart, 1> parts{
      {
          {
              .name = "0/color",
              .resolution = {6, 4},
              .data_origin = {0, 0},
              .data_size = {6, 4},
              .layers = layers,
              .attributes = attributes,
          },
      },
  };
  ASSERT_TRUE(ext::oiio::WriteMultipartExr(Path(), parts).has_value());

  const auto stored = ReadCheckpoint(Path());

  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  ASSERT_EQ(stored.value().frame.products.size(), 1U);
  EXPECT_EQ(stored.value().frame.products.front().resolution,
            (std::array<std::int32_t, 2>{6, 4}));
}

}  // namespace
}  // namespace umbra::umbra
