// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the table of render vars
// (include/umbra/contract/product/render_vars.h). The render nodes and the
// coordinator node learn from it what a var of each source is. Each row must
// agree with the rest of umbra:
// - The name is the AOV that the render buffer binds, and the sourceName
//   the stage authors. A wrong name leaves a var unbound.
// - The kind decides how the stage's RenderVar is read.
// - The rendered source is what a device fills. Only color, depth, normal,
//   albedo and the guiding direction may have one.
// - The channels size the buffer and the file's layer.
// - The denoise reads exactly the color, the albedo and the normal.
//
// ImageOf must hand a device the product's framing unchanged. A RenderVar
// prim's sourceType, sourceName and dataType must give the same var to
// every reader. The render delegate reads them through Hydra, and the
// coordinator node without it.

#include "umbra/contract/product/render_vars.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "umbra/contract/product/image.h"
#include "umbra/contract/product/render_product.h"

namespace umbra::contract::product {
namespace {

// Each source's row names the render var that its render buffer binds. The
// eight sources give color, denoised, depth, normal, albedo, guiding,
// lpe and primvar.
TEST(RenderVarOfTest, NamesTheRenderVarOfEachSource) {
  EXPECT_EQ(RenderVarOf(RenderVarSource::kColor).name, "color");
  EXPECT_EQ(RenderVarOf(RenderVarSource::kDenoisedColor).name, "denoised");
  EXPECT_EQ(RenderVarOf(RenderVarSource::kDepth).name, "depth");
  EXPECT_EQ(RenderVarOf(RenderVarSource::kNormal).name, "normal");
  EXPECT_EQ(RenderVarOf(RenderVarSource::kAlbedo).name, "albedo");
  EXPECT_EQ(RenderVarOf(RenderVarSource::kGuiding).name, "guiding");
  EXPECT_EQ(RenderVarOf(RenderVarSource::kLpe).name, "lpe");
  EXPECT_EQ(RenderVarOf(RenderVarSource::kPrimvar).name, "primvar");
}

// Every source is read as a raw var, except lpe and primvar. Those two are
// named by their sourceType.
TEST(RenderVarOfTest, GivesARawVarToEverySourceButLpeAndPrimvar) {
  EXPECT_EQ(RenderVarOf(RenderVarSource::kColor).kind, RenderVarKind::kRaw);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kDenoisedColor).kind,
            RenderVarKind::kRaw);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kDepth).kind, RenderVarKind::kRaw);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kNormal).kind, RenderVarKind::kRaw);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kAlbedo).kind, RenderVarKind::kRaw);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kGuiding).kind, RenderVarKind::kRaw);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kLpe).kind, RenderVarKind::kNamed);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kPrimvar).kind, RenderVarKind::kNamed);
}

// The devices render only color, depth, normal, albedo and the guiding
// direction. Denoised, lpe and primvar have no rendered source.
TEST(RenderVarOfTest, HasTheDevicesRenderOnlyTheQuantitiesTheyMeasure) {
  EXPECT_EQ(RenderVarOf(RenderVarSource::kColor).rendered, VarSource::kColor);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kDepth).rendered, VarSource::kDepth);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kNormal).rendered, VarSource::kNormal);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kAlbedo).rendered, VarSource::kAlbedo);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kGuiding).rendered,
            VarSource::kGuiding);
  EXPECT_FALSE(
      RenderVarOf(RenderVarSource::kDenoisedColor).rendered.has_value());
  EXPECT_FALSE(RenderVarOf(RenderVarSource::kLpe).rendered.has_value());
  EXPECT_FALSE(RenderVarOf(RenderVarSource::kPrimvar).rendered.has_value());
}

// Each source has the channels its quantity needs: 4 for color and
// denoised, 3 for normal, albedo, the guiding direction and lpe, 1 for depth.
TEST(RenderVarOfTest, GivesTheChannelsOfEachSource) {
  EXPECT_EQ(RenderVarOf(RenderVarSource::kColor).channels.Value(), 4U);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kDenoisedColor).channels.Value(), 4U);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kDepth).channels.Value(), 1U);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kNormal).channels.Value(), 3U);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kAlbedo).channels.Value(), 3U);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kGuiding).channels.Value(), 3U);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kLpe).channels.Value(), 3U);
  // A primvar var takes the components of its dataType, so its row holds 0.
  EXPECT_EQ(RenderVarOf(RenderVarSource::kPrimvar).channels.Value(), 0U);
}

// The denoise reads the color, the normal and the albedo, in the table's
// order. The missing inputs get their buffers in that order.
TEST(RenderVarsTest, DenoiseFromTheColorTheNormalAndTheAlbedo) {
  std::vector<RenderVarSource> inputs;
  for (const RenderVarTraits& var : kRenderVars) {
    if (var.denoise == DenoiseRole::kInput) {
      inputs.push_back(var.source);
    }
  }

  const std::vector<RenderVarSource> expected = {
      RenderVarSource::kColor,
      RenderVarSource::kNormal,
      RenderVarSource::kAlbedo,
  };
  EXPECT_EQ(inputs, expected);
}

// ImageOf hands a device the product's framing unchanged. A product of
// 640 × 480, a cropped window, pixels twice as wide as tall and the crop
// policy keeps all four values.
TEST(ImageOfTest, FramesTheImageOfAProduct) {
  constexpr PixelWindow kWindow = {
      .first = {10, 20},
      .end = {630, 460},
  };
  RenderProduct product;
  product.resolution = {640, 480};
  product.window = kWindow;
  product.pixel_aspect_ratio = 2.0F;
  product.aspect_ratio_conform_policy = AspectRatioConformPolicy::kCropAperture;

  const Image image = ImageOf(product);

  EXPECT_EQ(image.resolution, (std::array<std::int32_t, 2>{640, 480}));
  EXPECT_EQ(image.window, kWindow);
  EXPECT_FLOAT_EQ(image.pixel_aspect_ratio, 2.0F);
  EXPECT_EQ(image.aspect_ratio_conform_policy,
            AspectRatioConformPolicy::kCropAperture);
}

// A raw var's source comes from its sourceName. "depth", "denoised" and
// "guiding" have one. "primId" has none, since umbra renders no such
// var.
TEST(SourceOfTest, ReadsARawVarByItsSourceName) {
  EXPECT_EQ(SourceOf("raw", "depth"), RenderVarSource::kDepth);
  EXPECT_EQ(SourceOf("raw", "denoised"), RenderVarSource::kDenoisedColor);
  EXPECT_EQ(SourceOf("raw", "guiding"), RenderVarSource::kGuiding);
  EXPECT_EQ(SourceOf("raw", "primId"), std::nullopt);
}

// An lpe or primvar var keeps its source, whatever its sourceName. An
// intrinsic var has none, even one named "color".
TEST(SourceOfTest, KeepsLpeAndPrimvarVarsAndNoIntrinsicOne) {
  EXPECT_EQ(SourceOf("lpe", "C<RD>L"), RenderVarSource::kLpe);
  EXPECT_EQ(SourceOf("primvar", "st"), RenderVarSource::kPrimvar);
  EXPECT_EQ(SourceOf("intrinsic", "color"), std::nullopt);
}

// A primvar var takes the components of its dataType. A source of fixed
// channels ignores its dataType. texCoord2f gives 2, quath gives 4, and
// matrix4d, with 16, has no render buffer.
TEST(VarChannelsTest, GivesAPrimvarTheComponentsOfItsDataType) {
  EXPECT_EQ(VarChannels(RenderVarSource::kColor, "float"),
            base::quantity::ChannelCount(4));
  EXPECT_EQ(VarChannels(RenderVarSource::kPrimvar, "texCoord2f"),
            base::quantity::ChannelCount(2));
  EXPECT_EQ(VarChannels(RenderVarSource::kPrimvar, "quath"),
            base::quantity::ChannelCount(4));
  EXPECT_EQ(VarChannels(RenderVarSource::kPrimvar, "matrix4d"), std::nullopt);
}

// A channel is float only when its prim authors a dataType that is not a
// half type. No dataType, color3h and half give kHalf. color3f gives kFloat.
TEST(ChannelTypeOfTest, IsFloatOnlyForAnAuthoredTypeThatIsNotHalf) {
  EXPECT_EQ(ChannelTypeOf(std::nullopt), ChannelType::kHalf);
  EXPECT_EQ(ChannelTypeOf("color3h"), ChannelType::kHalf);
  EXPECT_EQ(ChannelTypeOf("half"), ChannelType::kHalf);
  EXPECT_EQ(ChannelTypeOf("color3f"), ChannelType::kFloat);
}

}  // namespace
}  // namespace umbra::contract::product
