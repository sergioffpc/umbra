// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a product's buffer layout, the key the render task keeps a
// product's render buffers by across frames. Two properties make it right.
// It names exactly the buffers the render needs: one per render var, in
// the product's order so that buffer i holds its var i, plus the
// denoise's inputs (color, normal, albedo) the product has no var of, so
// that a denoised var always has its color and auxiliary features.
// And it is equal across two frames exactly when the same buffers can
// serve both: what does not change the buffers (the file, the samples, a
// var's name) leaves it equal, and what does (the data window's size, a
// var's channels, a var more) makes it differ, so buffers are neither
// reallocated for nothing nor reused when they no longer fit.

#include "umbra/render/buffer_layout.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "umbra/device/image.h"
#include "umbra/render/render_product.h"
#include "umbra/render/render_vars.h"

namespace umbra::render {
namespace {

// A var of `source` with `channels` channels.
RenderVar Var(std::string name, RenderVarSource source,
              std::uint32_t channels) {
  return {
      .name = std::move(name),
      .source = source,
      .source_name = {},
      .type = ChannelType::kFloat,
      .channels = channels,
  };
}

// A product of `vars` over a 640 × 480 data window.
RenderProduct Product(std::vector<RenderVar> vars) {
  RenderProduct product;
  product.file = "render/beauty.0001.exr";
  product.resolution = {640, 480};
  product.window = {.x_min = 0, .y_min = 0, .x_end = 640, .y_end = 480};
  product.vars = std::move(vars);
  return product;
}

TEST(LayoutOfTest, GivesABufferPerVarInItsOrderOverTheDataWindow) {
  RenderProduct product = Product({
      Var("color", RenderVarSource::kColor, 4),
      Var("depth", RenderVarSource::kDepth, 1),
  });
  product.window = {.x_min = 10, .y_min = 20, .x_end = 110, .y_end = 70};

  const BufferLayout layout = LayoutOf(product);

  EXPECT_EQ(layout.width, 100);
  EXPECT_EQ(layout.height, 50);
  const std::vector<BufferSlot> expected = {
      {.source = RenderVarSource::kColor, .channels = 4},
      {.source = RenderVarSource::kDepth, .channels = 1},
  };
  EXPECT_EQ(layout.slots, expected);
}

// Every buffer says how its plane of a film folds, as its source's row of
// kRenderVars does: every source a device renders today is a running mean
// (docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md).
TEST(LayoutOfTest, GivesEachBufferItsSourcesFoldKind) {
  const RenderProduct product = Product({
      Var("denoised", RenderVarSource::kDenoisedColor, 4),
      Var("depth", RenderVarSource::kDepth, 1),
  });

  const BufferLayout layout = LayoutOf(product);

  ASSERT_FALSE(layout.slots.empty());
  for (const BufferSlot& slot : layout.slots) {
    EXPECT_EQ(slot.fold, RenderVarOf(slot.source).fold);
    EXPECT_EQ(slot.fold, device::FoldKind::kMean);
  }
}

TEST(LayoutOfTest, AddsTheDenoiseInputsTheProductHasNoVarOf) {
  const RenderProduct product = Product({
      Var("denoised", RenderVarSource::kDenoisedColor, 4),
      Var("color", RenderVarSource::kColor, 4),
  });

  const std::vector<BufferSlot> expected = {
      {.source = RenderVarSource::kDenoisedColor, .channels = 4},
      {.source = RenderVarSource::kColor, .channels = 4},
      {.source = RenderVarSource::kNormal, .channels = 3},
      {.source = RenderVarSource::kAlbedo, .channels = 3},
  };
  EXPECT_EQ(LayoutOf(product).slots, expected);
}

// The color the denoise reads is RGBA, as the color var is, whichever vars
// the product has.
TEST(LayoutOfTest, AddsAnRgbaColorToADenoiseWithNoColorVar) {
  const RenderProduct product = Product({
      Var("denoised", RenderVarSource::kDenoisedColor, 4),
      Var("normal", RenderVarSource::kNormal, 3),
  });

  const std::vector<BufferSlot> expected = {
      {.source = RenderVarSource::kDenoisedColor, .channels = 4},
      {.source = RenderVarSource::kNormal, .channels = 3},
      {.source = RenderVarSource::kColor, .channels = 4},
      {.source = RenderVarSource::kAlbedo, .channels = 3},
  };
  EXPECT_EQ(LayoutOf(product).slots, expected);
}

// Neither the file, nor the samples per pixel, nor a var's name changes a
// buffer: the next frame reuses them.
TEST(LayoutOfTest, IsTheSameOnTheNextFrameOfTheSameImages) {
  const RenderProduct first = Product({
      Var("color", RenderVarSource::kColor, 4),
  });
  RenderProduct next = first;
  next.file = "render/beauty.0002.exr";
  next.samples_per_pixel = 16;
  next.vars.front().name = "beauty";

  EXPECT_EQ(LayoutOf(first), LayoutOf(next));
}

TEST(LayoutOfTest, ChangesWithTheDataWindowsSize) {
  const RenderProduct first = Product({
      Var("color", RenderVarSource::kColor, 4),
  });
  RenderProduct next = first;
  next.window.x_end = 320;

  EXPECT_NE(LayoutOf(first), LayoutOf(next));
}

TEST(LayoutOfTest, ChangesWithTheVars) {
  const RenderProduct first = Product({
      Var("primvar", RenderVarSource::kPrimvar, 2),
  });
  RenderProduct channels = first;
  channels.vars.front().channels = 3;
  RenderProduct added = first;
  added.vars.push_back(Var("depth", RenderVarSource::kDepth, 1));

  EXPECT_NE(LayoutOf(first), LayoutOf(channels));
  EXPECT_NE(LayoutOf(first), LayoutOf(added));
}

}  // namespace
}  // namespace umbra::render
