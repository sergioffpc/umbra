// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the rules that turn a RenderSettings prim into render products,
// include/umbra/render/settings_products.h, on descriptions written by hand:
// the implicit product of settings that name none, the precedence of
// umbra:samplesPerPixel and its default, the vars left out, and each
// settings a render cannot use. The render delegate and the coordinator
// both convert through it, so these rules hold for both.

#include "umbra/render/settings_products.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "umbra/core/error.h"
#include "umbra/device/image.h"
#include "umbra/render/render_product.h"

namespace umbra::render {
namespace {

// A product of one color var seen through /camera, named beauty.$F4.exr,
// of an 8 × 4 image.
ProductDescription Beauty() {
  ProductDescription product;
  product.path = "/Render/beauty";
  product.name = "beauty.$F4.exr";
  product.camera = "/camera";
  product.framing.resolution = {8, 4};
  product.vars.push_back({
      .name = "color",
      .source_type = "raw",
      .source_name = "color",
      .data_type = "color3f",
      .data_type_authored = DataTypeAuthored::kNo,
  });
  return product;
}

// Settings of one product, Beauty.
SettingsDescription OneProduct() {
  SettingsDescription settings;
  settings.path = "/Render/settings";
  settings.camera = "/camera";
  settings.products.push_back(Beauty());
  return settings;
}

// The naming of frame 12 of shots/shot010.usda.
constexpr ProductNaming kFrame12{.scene = "shots/shot010.usda",
                                 .time_code = 12.0};

// An int authored on a prim.
AuthoredSamples Samples(std::int32_t value) {
  return {.authored = SamplesAuthored::kInt, .value = value};
}

TEST(SettingsProductsTest, ExpandsTheFileAndFindsTheWindow) {
  SettingsDescription settings = OneProduct();
  settings.products.at(0).framing.data_window_ndc = {0.0F, 0.0F, 0.5F, 1.0F};
  const auto converted = ProductsOf(settings, kFrame12);
  ASSERT_TRUE(converted.has_value()) << converted.error().message();
  ASSERT_EQ(converted->products.size(), 1U);
  const RenderProduct& product = converted->products.at(0);
  EXPECT_EQ(product.path, "/Render/beauty");
  EXPECT_EQ(product.file, "beauty.0012.exr");
  // The left half of 8 pixels' width: the 4 whose centers lie in it.
  EXPECT_EQ(product.window.width(), 4);
  EXPECT_EQ(product.window.height(), 4);
  ASSERT_EQ(product.vars.size(), 1U);
  EXPECT_EQ(product.vars.at(0).source, RenderVarSource::kColor);
  EXPECT_EQ(product.vars.at(0).type, ChannelType::kHalf);
  EXPECT_EQ(product.vars.at(0).channels, 4U);
}

TEST(SettingsProductsTest, SamplesPerPixelDefaultTo64) {
  const auto converted = ProductsOf(OneProduct(), kFrame12);
  ASSERT_TRUE(converted.has_value()) << converted.error().message();
  EXPECT_EQ(converted->products.at(0).samples_per_pixel, 64U);
}

TEST(SettingsProductsTest, TheProductsSamplesTakePrecedenceOverTheSettings) {
  SettingsDescription settings = OneProduct();
  settings.samples_per_pixel = Samples(8);
  settings.products.push_back(Beauty());
  settings.products.at(1).samples_per_pixel = Samples(2);
  const auto converted = ProductsOf(settings, kFrame12);
  ASSERT_TRUE(converted.has_value()) << converted.error().message();
  EXPECT_EQ(converted->products.at(0).samples_per_pixel, 8U);
  EXPECT_EQ(converted->products.at(1).samples_per_pixel, 2U);
}

TEST(SettingsProductsTest, RefusesSamplesThatAreNotAnIntAboveZero) {
  SettingsDescription zero = OneProduct();
  zero.products.at(0).samples_per_pixel = Samples(0);
  const auto refused = ProductsOf(zero, kFrame12);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code(), core::ErrorCode::kInvalidArgument);
  EXPECT_EQ(refused.error().message(),
            "/Render/beauty: umbra:samplesPerPixel must be an int above 0");
  SettingsDescription other = OneProduct();
  other.samples_per_pixel = {.authored = SamplesAuthored::kOtherType,
                             .value = 0};
  const auto other_refused = ProductsOf(other, kFrame12);
  ASSERT_FALSE(other_refused.has_value());
  EXPECT_EQ(other_refused.error().message(),
            "/Render/settings: umbra:samplesPerPixel must be an int above 0");
}

TEST(SettingsProductsTest, SettingsWithNoProductsImplyOneColorProduct) {
  SettingsDescription settings;
  settings.path = "/Render/settings";
  settings.camera = "/camera";
  settings.framing.resolution = {4, 2};
  settings.framing.aspect_ratio_conform_policy = "cropAperture";
  settings.framing.depth_of_field = device::DepthOfField::kDisabled;
  settings.samples_per_pixel = Samples(3);
  const auto converted = ProductsOf(settings, kFrame12);
  ASSERT_TRUE(converted.has_value()) << converted.error().message();
  ASSERT_EQ(converted->products.size(), 1U);
  const RenderProduct& product = converted->products.at(0);
  EXPECT_EQ(product.path, "/Render/settings");
  EXPECT_EQ(product.file, "shot010.0012.exr");
  EXPECT_EQ(product.resolution, (std::array<std::int32_t, 2>{4, 2}));
  EXPECT_EQ(product.aspect_ratio_conform_policy,
            device::AspectRatioConformPolicy::kCropAperture);
  EXPECT_EQ(product.depth_of_field, device::DepthOfField::kDisabled);
  EXPECT_EQ(product.samples_per_pixel, 3U);
  ASSERT_EQ(product.vars.size(), 1U);
  EXPECT_EQ(product.vars.at(0).name, "color");
  EXPECT_EQ(product.vars.at(0).type, ChannelType::kHalf);
}

TEST(SettingsProductsTest, LeavesOutTheVarsUmbraDoesNotRender) {
  SettingsDescription settings = OneProduct();
  settings.products.at(0).vars.push_back({
      .name = "primId",
      .source_type = "raw",
      .source_name = {},
      .data_type = "int",
      .data_type_authored = DataTypeAuthored::kYes,
  });
  settings.products.at(0).vars.push_back({
      .name = "xform",
      .source_type = "primvar",
      .source_name = {},
      .data_type = "matrix4d",
      .data_type_authored = DataTypeAuthored::kYes,
  });
  settings.products.at(0).vars.push_back({
      .name = "depth",
      .source_type = "raw",
      .source_name = {},
      .data_type = "float",
      .data_type_authored = DataTypeAuthored::kYes,
  });
  const auto converted = ProductsOf(settings, kFrame12);
  ASSERT_TRUE(converted.has_value()) << converted.error().message();
  const RenderProduct& product = converted->products.at(0);
  ASSERT_EQ(product.vars.size(), 2U);
  EXPECT_EQ(product.vars.at(1).name, "depth");
  EXPECT_EQ(product.vars.at(1).type, ChannelType::kFloat);
  ASSERT_EQ(converted->left_out.size(), 2U);
  EXPECT_EQ(converted->left_out.at(0).product, "/Render/beauty");
  EXPECT_EQ(converted->left_out.at(0).what, "primId");
  EXPECT_EQ(converted->left_out.at(1).what, "xform as matrix4d");
}

// The message ProductsOf fails `settings` with, or "" when it converts them.
std::string Refusal(const SettingsDescription& settings) {
  const auto converted = ProductsOf(settings, kFrame12);
  return converted.has_value() ? std::string()
                               : std::string(converted.error().message());
}

TEST(SettingsProductsTest, RefusesWhatARenderCannotUse) {
  SettingsDescription no_vars = OneProduct();
  no_vars.products.at(0).vars.clear();
  EXPECT_EQ(Refusal(no_vars),
            "render product /Render/beauty has no orderedVars");
  SettingsDescription no_camera = OneProduct();
  no_camera.products.at(0).camera.clear();
  EXPECT_EQ(Refusal(no_camera), "render product /Render/beauty has no camera");
  SettingsDescription none_rendered = OneProduct();
  none_rendered.products.at(0).vars.at(0).source_type = "intrinsic";
  EXPECT_EQ(Refusal(none_rendered),
            "render product /Render/beauty has no var umbra renders");
  SettingsDescription empty_window = OneProduct();
  empty_window.products.at(0).framing.data_window_ndc = {0.5F, 0.0F, 0.5F,
                                                         1.0F};
  EXPECT_EQ(Refusal(empty_window),
            "render product /Render/beauty: its dataWindowNDC (0.5, 0, 0.5, "
            "1) holds no pixel of its 8x4 resolution");
  SettingsDescription implicit;
  implicit.path = "/Render/settings";
  EXPECT_EQ(Refusal(implicit),
            "render settings /Render/settings have no camera");
}

TEST(ConformPolicyOfTest, ReadsEachTokenAndFallsBackToExpand) {
  using enum device::AspectRatioConformPolicy;
  EXPECT_EQ(ConformPolicyOf("cropAperture"), kCropAperture);
  EXPECT_EQ(ConformPolicyOf("adjustApertureWidth"), kAdjustApertureWidth);
  EXPECT_EQ(ConformPolicyOf("adjustApertureHeight"), kAdjustApertureHeight);
  EXPECT_EQ(ConformPolicyOf("adjustPixelAspectRatio"), kAdjustPixelAspectRatio);
  EXPECT_EQ(ConformPolicyOf("expandAperture"), kExpandAperture);
  EXPECT_EQ(ConformPolicyOf(""), kExpandAperture);
}

}  // namespace
}  // namespace umbra::render
