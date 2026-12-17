// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the table of render vars, the one place every part of the
// render delegate learns what a var of each source is. Each row must agree
// with the rest of umbra: its name is the AOV its render buffer binds and
// the sourceName the stage authors, so a wrong one leaves a var unbound;
// its kind decides how the stage's RenderVar is read; its rendered source
// is what a device fills, so only color, depth, normal and albedo may have
// one; its channels size the buffer and the file's layer; and the denoise
// must read exactly the color and its two auxiliary features, the albedo
// and the normal. ImageOf must hand a device the product's framing
// unchanged. And a RenderVar prim's sourceType, sourceName and dataType
// must give the same var whoever reads them, the delegate through Hydra or
// the coordinator without it.

#include "umbra/render/render_vars.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "umbra/device/image.h"
#include "umbra/render/render_product.h"

namespace umbra::render {
namespace {

TEST(RenderVarOfTest, NamesTheRenderVarOfEachSource) {
  EXPECT_EQ(RenderVarOf(RenderVarSource::kColor).name, "color");
  EXPECT_EQ(RenderVarOf(RenderVarSource::kDenoisedColor).name, "denoised");
  EXPECT_EQ(RenderVarOf(RenderVarSource::kDepth).name, "depth");
  EXPECT_EQ(RenderVarOf(RenderVarSource::kNormal).name, "normal");
  EXPECT_EQ(RenderVarOf(RenderVarSource::kAlbedo).name, "albedo");
  EXPECT_EQ(RenderVarOf(RenderVarSource::kLpe).name, "lpe");
  EXPECT_EQ(RenderVarOf(RenderVarSource::kPrimvar).name, "primvar");
}

TEST(RenderVarOfTest, GivesARawVarToEverySourceButLpeAndPrimvar) {
  EXPECT_EQ(RenderVarOf(RenderVarSource::kColor).kind, RenderVarKind::kRaw);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kDenoisedColor).kind,
            RenderVarKind::kRaw);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kDepth).kind, RenderVarKind::kRaw);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kNormal).kind, RenderVarKind::kRaw);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kAlbedo).kind, RenderVarKind::kRaw);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kLpe).kind, RenderVarKind::kNamed);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kPrimvar).kind, RenderVarKind::kNamed);
}

TEST(RenderVarOfTest, HasTheDevicesRenderOnlyColorDepthNormalAndAlbedo) {
  EXPECT_EQ(RenderVarOf(RenderVarSource::kColor).rendered,
            device::VarSource::kColor);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kDepth).rendered,
            device::VarSource::kDepth);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kNormal).rendered,
            device::VarSource::kNormal);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kAlbedo).rendered,
            device::VarSource::kAlbedo);
  EXPECT_FALSE(
      RenderVarOf(RenderVarSource::kDenoisedColor).rendered.has_value());
  EXPECT_FALSE(RenderVarOf(RenderVarSource::kLpe).rendered.has_value());
  EXPECT_FALSE(RenderVarOf(RenderVarSource::kPrimvar).rendered.has_value());
}

TEST(RenderVarOfTest, GivesTheChannelsOfEachSource) {
  EXPECT_EQ(RenderVarOf(RenderVarSource::kColor).channels, 4U);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kDenoisedColor).channels, 4U);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kDepth).channels, 1U);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kNormal).channels, 3U);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kAlbedo).channels, 3U);
  EXPECT_EQ(RenderVarOf(RenderVarSource::kLpe).channels, 3U);
  // A primvar var has as many as its dataType has components.
  EXPECT_EQ(RenderVarOf(RenderVarSource::kPrimvar).channels, 0U);
}

// In the table's order, which is the order the missing inputs get their
// buffers in.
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

TEST(ImageOfTest, FramesTheImageOfAProduct) {
  constexpr device::PixelWindow kWindow = {
      .x_min = 10,
      .y_min = 20,
      .x_end = 630,
      .y_end = 460,
  };
  RenderProduct product;
  product.resolution = {640, 480};
  product.window = kWindow;
  product.pixel_aspect_ratio = 2.0F;
  product.aspect_ratio_conform_policy = AspectRatioConformPolicy::kCropAperture;

  const device::Image image = ImageOf(product);

  EXPECT_EQ(image.resolution, (std::array<std::int32_t, 2>{640, 480}));
  EXPECT_EQ(image.window, kWindow);
  EXPECT_FLOAT_EQ(image.pixel_aspect_ratio, 2.0F);
  EXPECT_EQ(image.aspect_ratio_conform_policy,
            AspectRatioConformPolicy::kCropAperture);
}

TEST(SourceOfTest, ReadsARawVarByItsSourceName) {
  EXPECT_EQ(SourceOf("raw", "depth"), RenderVarSource::kDepth);
  EXPECT_EQ(SourceOf("raw", "denoised"), RenderVarSource::kDenoisedColor);
  EXPECT_EQ(SourceOf("raw", "primId"), std::nullopt);
}

TEST(SourceOfTest, KeepsLpeAndPrimvarVarsAndNoIntrinsicOne) {
  EXPECT_EQ(SourceOf("lpe", "C<RD>L"), RenderVarSource::kLpe);
  EXPECT_EQ(SourceOf("primvar", "st"), RenderVarSource::kPrimvar);
  EXPECT_EQ(SourceOf("intrinsic", "color"), std::nullopt);
}

TEST(VarChannelsTest, GivesAPrimvarTheComponentsOfItsDataType) {
  EXPECT_EQ(VarChannels(RenderVarSource::kColor, "float"), 4U);
  EXPECT_EQ(VarChannels(RenderVarSource::kPrimvar, "texCoord2f"), 2U);
  EXPECT_EQ(VarChannels(RenderVarSource::kPrimvar, "quath"), 4U);
  EXPECT_EQ(VarChannels(RenderVarSource::kPrimvar, "matrix4d"), std::nullopt);
}

TEST(ChannelTypeOfTest, IsFloatOnlyForAnAuthoredTypeThatIsNotHalf) {
  EXPECT_EQ(ChannelTypeOf(std::nullopt), ChannelType::kHalf);
  EXPECT_EQ(ChannelTypeOf("color3h"), ChannelType::kHalf);
  EXPECT_EQ(ChannelTypeOf("half"), ChannelType::kHalf);
  EXPECT_EQ(ChannelTypeOf("color3f"), ChannelType::kFloat);
}

}  // namespace
}  // namespace umbra::render
