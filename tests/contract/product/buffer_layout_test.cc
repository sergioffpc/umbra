// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a product's buffer layout. The render task keeps a product's
// render buffers across frames, keyed by the layout. Two properties make
// the layout right:
// 1. It names exactly the buffers the render needs. There is one buffer per
//    render var, in the product's order, so buffer i holds var i. Then come
//    the denoise inputs (color, normal, albedo) that the product has no var
//    of. A denoised var then always has its color and auxiliary features.
// 2. Two frames' layouts are equal exactly when the same buffers can serve
//    both. The file, the samples and a var's name leave the layout equal.
//    The data window's size, a var's channels and an added var change it.
//    So buffers are neither reallocated for nothing nor reused when they no
//    longer fit.

#include "umbra/contract/product/buffer_layout.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/product/render_vars.h"

namespace umbra::contract::product {
namespace {

// Returns a var of `source` with `channels` channels, named `name`.
RenderVar Var(std::string name, RenderVarSource source,
              std::uint32_t channels) {
  return {
      .name = std::move(name),
      .source = source,
      .source_name = {},
      .type = ChannelType::kFloat,
      .channels = base::quantity::ChannelCount(channels),
  };
}

// Returns a product of `vars` over a 640 × 480 data window.
RenderProduct Product(std::vector<RenderVar> vars) {
  RenderProduct product;
  product.file = "render/beauty.0001.exr";
  product.resolution = {640, 480};
  product.window = {.x_min = 0, .y_min = 0, .x_end = 640, .y_end = 480};
  product.vars = std::move(vars);
  return product;
}

// The layout has one buffer per var, in the product's order, the size of
// the data window. A product of color and depth over a 100 × 50 window
// gives two buffers of 100 × 50.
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
      {.source = RenderVarSource::kColor,
       .channels = base::quantity::ChannelCount(4)},
      {.source = RenderVarSource::kDepth,
       .channels = base::quantity::ChannelCount(1)},
  };
  EXPECT_EQ(layout.slots, expected);
}

// Every buffer takes its fold kind from its source's row of kRenderVars.
// Every source that a device renders folds as a running mean
// (docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md). A
// product of denoised and depth shows it on every buffer.
TEST(LayoutOfTest, GivesEachBufferItsSourcesFoldKind) {
  const RenderProduct product = Product({
      Var("denoised", RenderVarSource::kDenoisedColor, 4),
      Var("depth", RenderVarSource::kDepth, 1),
  });

  const BufferLayout layout = LayoutOf(product);

  ASSERT_FALSE(layout.slots.empty());
  for (const BufferSlot& slot : layout.slots) {
    EXPECT_EQ(slot.fold, RenderVarOf(slot.source).fold);
    EXPECT_EQ(slot.fold, FoldKind::kMean);
  }
}

// A denoised var adds a buffer for each denoise input with no var. A
// product of denoised and color gains normal and albedo, in that order.
TEST(LayoutOfTest, AddsTheDenoiseInputsTheProductHasNoVarOf) {
  const RenderProduct product = Product({
      Var("denoised", RenderVarSource::kDenoisedColor, 4),
      Var("color", RenderVarSource::kColor, 4),
  });

  const std::vector<BufferSlot> expected = {
      {.source = RenderVarSource::kDenoisedColor,
       .channels = base::quantity::ChannelCount(4)},
      {.source = RenderVarSource::kColor,
       .channels = base::quantity::ChannelCount(4)},
      {.source = RenderVarSource::kNormal,
       .channels = base::quantity::ChannelCount(3)},
      {.source = RenderVarSource::kAlbedo,
       .channels = base::quantity::ChannelCount(3)},
  };
  EXPECT_EQ(LayoutOf(product).slots, expected);
}

// The color that the denoise reads is RGBA, as the color var is, whichever
// vars the product has. A product of denoised and normal gains a color of
// four channels, then albedo.
TEST(LayoutOfTest, AddsAnRgbaColorToADenoiseWithNoColorVar) {
  const RenderProduct product = Product({
      Var("denoised", RenderVarSource::kDenoisedColor, 4),
      Var("normal", RenderVarSource::kNormal, 3),
  });

  const std::vector<BufferSlot> expected = {
      {.source = RenderVarSource::kDenoisedColor,
       .channels = base::quantity::ChannelCount(4)},
      {.source = RenderVarSource::kNormal,
       .channels = base::quantity::ChannelCount(3)},
      {.source = RenderVarSource::kColor,
       .channels = base::quantity::ChannelCount(4)},
      {.source = RenderVarSource::kAlbedo,
       .channels = base::quantity::ChannelCount(3)},
  };
  EXPECT_EQ(LayoutOf(product).slots, expected);
}

// The layout stays equal when nothing that shapes a buffer changes. The
// next frame changes the file, the samples per pixel and a var's name, and
// reuses the buffers.
TEST(LayoutOfTest, IsTheSameOnTheNextFrameOfTheSameImages) {
  const RenderProduct first = Product({
      Var("color", RenderVarSource::kColor, 4),
  });
  RenderProduct next = first;
  next.file = "render/beauty.0002.exr";
  next.samples_per_pixel = base::quantity::SampleCount(16);
  next.vars.front().name = "beauty";

  EXPECT_EQ(LayoutOf(first), LayoutOf(next));
}

// The layout changes with the data window's size. A window narrowed from
// 640 to 320 pixels gives another layout.
TEST(LayoutOfTest, ChangesWithTheDataWindowsSize) {
  const RenderProduct first = Product({
      Var("color", RenderVarSource::kColor, 4),
  });
  RenderProduct next = first;
  next.window.x_end = 320;

  EXPECT_NE(LayoutOf(first), LayoutOf(next));
}

// The layout changes with the vars. A var of 3 channels instead of 2, or
// an added depth var, gives another layout.
TEST(LayoutOfTest, ChangesWithTheVars) {
  const RenderProduct first = Product({
      Var("primvar", RenderVarSource::kPrimvar, 2),
  });
  RenderProduct channels = first;
  channels.vars.front().channels = base::quantity::ChannelCount(3);
  RenderProduct added = first;
  added.vars.push_back(Var("depth", RenderVarSource::kDepth, 1));

  EXPECT_NE(LayoutOf(first), LayoutOf(channels));
  EXPECT_NE(LayoutOf(first), LayoutOf(added));
}

}  // namespace
}  // namespace umbra::contract::product
