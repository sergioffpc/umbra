// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the rules that turn a RenderSettings prim into render products
// (include/umbra/contract/product/settings_products.h). The tests run on
// descriptions written by hand. They cover:
//
// - the implicit product of settings that name none;
// - the precedence of umbra:samplesPerPixel, and its default;
// - the vars left out, the denoised var among them;
// - the var names that umbra keeps for its own layers;
// - each kind of settings that a render cannot use;
// - umbra:imageTileOrder, its three values and its default;
// - the crop of a run, and the products that it leaves without a pixel.
//
// The render delegate and the coordinator node both convert through these
// rules. So the rules hold for both.

#include "umbra/contract/product/settings_products.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/crop.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/product/render_product.h"

namespace umbra::contract::product {
namespace {

using ::testing::HasSubstr;

// A product of one color var, seen through /camera, named beauty.$F4.exr,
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
                                 .time_code = base::quantity::TimeCode(12.0)};

// umbra:samplesPerPixel authored on a prim as the int `value`.
AuthoredSamples Samples(std::int32_t value) {
  return {.authored = SamplesAuthored::kInt, .value = value};
}

// A product's file has its frame expanded, and its window holds the pixels
// of its dataWindowNDC. Here the left half of an 8 × 4 image at frame 12
// gives beauty.0012.exr and a 4 × 4 window.
TEST(SettingsProductsTest, ExpandsTheFileAndFindsTheWindow) {
  SettingsDescription settings = OneProduct();
  settings.products.at(0).framing.data_window_ndc = {0.0F, 0.0F, 0.5F, 1.0F};
  const auto converted = ProductsOf(settings, kFrame12, std::nullopt);
  ASSERT_TRUE(converted.has_value()) << converted.error().message();
  ASSERT_EQ(converted->products.size(), 1U);
  const RenderProduct& product = converted->products.at(0);
  EXPECT_EQ(product.path, "/Render/beauty");
  EXPECT_EQ(product.file, "beauty.0012.exr");
  // The left half of 8 pixels' width holds the 4 whose centers lie in it.
  EXPECT_EQ(product.window.width(), 4);
  EXPECT_EQ(product.window.height(), 4);
  ASSERT_EQ(product.vars.size(), 1U);
  EXPECT_EQ(product.vars.at(0).source, RenderVarSource::kColor);
  EXPECT_EQ(product.vars.at(0).type, ChannelType::kHalf);
  EXPECT_EQ(product.vars.at(0).channels.Value(), 4U);
}

// A product's samples per pixel default to 64 when neither the product nor
// the settings author umbra:samplesPerPixel.
TEST(SettingsProductsTest, SamplesPerPixelDefaultTo64) {
  const auto converted = ProductsOf(OneProduct(), kFrame12, std::nullopt);
  ASSERT_TRUE(converted.has_value()) << converted.error().message();
  EXPECT_EQ(converted->products.at(0).samples_per_pixel,
            base::quantity::SampleCount(64));
}

// A product's own umbra:samplesPerPixel takes precedence over the settings'.
// With 8 on the settings, a product of none takes 8 and a product of 2
// takes 2.
TEST(SettingsProductsTest, TheProductsSamplesTakePrecedenceOverTheSettings) {
  SettingsDescription settings = OneProduct();
  settings.samples_per_pixel = Samples(8);
  settings.products.push_back(Beauty());
  settings.products.at(1).samples_per_pixel = Samples(2);
  const auto converted = ProductsOf(settings, kFrame12, std::nullopt);
  ASSERT_TRUE(converted.has_value()) << converted.error().message();
  EXPECT_EQ(converted->products.at(0).samples_per_pixel,
            base::quantity::SampleCount(8));
  EXPECT_EQ(converted->products.at(1).samples_per_pixel,
            base::quantity::SampleCount(2));
}

// umbra:samplesPerPixel must be an int above 0, and the error names the
// prim. Here a product authors 0, and settings author a value of another
// type.
TEST(SettingsProductsTest, RefusesSamplesThatAreNotAnIntAboveZero) {
  SettingsDescription zero = OneProduct();
  zero.products.at(0).samples_per_pixel = Samples(0);
  const auto refused = ProductsOf(zero, kFrame12, std::nullopt);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code(), base::core::ErrorCode::kInvalidArgument);
  EXPECT_EQ(refused.error().message(),
            "/Render/beauty: umbra:samplesPerPixel must be an int above 0");
  SettingsDescription other = OneProduct();
  other.samples_per_pixel = {.authored = SamplesAuthored::kOtherType,
                             .value = 0};
  const auto other_refused = ProductsOf(other, kFrame12, std::nullopt);
  ASSERT_FALSE(other_refused.has_value());
  EXPECT_EQ(other_refused.error().message(),
            "/Render/settings: umbra:samplesPerPixel must be an int above 0");
}

// Path guiding is as the settings author umbra:pathGuiding, and off when they
// author nothing: a stage is guided only when it asks for it. A value of
// another type is an error that names the prim.
TEST(PathGuidingOfTest, IsAsAuthoredAndOffWhenNot) {
  EXPECT_EQ(PathGuidingOf({}, "/Render/settings"), PathGuiding::kOff);
  EXPECT_EQ(PathGuidingOf({.authored = GuidingAuthored::kBool,
                           .value = PathGuiding::kOff},
                          "/Render/settings"),
            PathGuiding::kOff);
  EXPECT_EQ(PathGuidingOf(
                {.authored = GuidingAuthored::kBool, .value = PathGuiding::kOn},
                "/Render/settings"),
            PathGuiding::kOn);
  const auto refused = PathGuidingOf(
      {.authored = GuidingAuthored::kOtherType, .value = PathGuiding::kOn},
      "/Render/settings");
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code(), base::core::ErrorCode::kInvalidArgument);
  EXPECT_EQ(refused.error().message(),
            "/Render/settings: umbra:pathGuiding must be a bool");
}

// Each product keeps the path of the camera prim it sees through: its own,
// or, for the implicit product, the settings'.
TEST(SettingsProductsTest, KeepsTheCameraPrim) {
  SettingsDescription settings = OneProduct();
  settings.products.at(0).camera = "/side";
  const auto converted = ProductsOf(settings, kFrame12, std::nullopt);
  ASSERT_TRUE(converted.has_value()) << converted.error().message();
  EXPECT_EQ(converted->products.at(0).camera_prim, "/side");
  settings.products.clear();
  const auto implicit = ProductsOf(settings, kFrame12, std::nullopt);
  ASSERT_TRUE(implicit.has_value()) << implicit.error().message();
  EXPECT_EQ(implicit->products.at(0).camera_prim, "/camera");
}

// Settings that name no product imply one product of a half color var. It
// is named after the scene and takes the settings' framing and samples.
TEST(SettingsProductsTest, SettingsWithNoProductsImplyOneColorProduct) {
  SettingsDescription settings;
  settings.path = "/Render/settings";
  settings.camera = "/camera";
  settings.framing.resolution = {4, 2};
  settings.framing.aspect_ratio_conform_policy = "cropAperture";
  settings.framing.depth_of_field = DepthOfField::kDisabled;
  settings.samples_per_pixel = Samples(3);
  const auto converted = ProductsOf(settings, kFrame12, std::nullopt);
  ASSERT_TRUE(converted.has_value()) << converted.error().message();
  ASSERT_EQ(converted->products.size(), 1U);
  const RenderProduct& product = converted->products.at(0);
  EXPECT_EQ(product.path, "/Render/settings");
  EXPECT_EQ(product.file, "shot010.0012.exr");
  EXPECT_EQ(product.resolution, (std::array<std::int32_t, 2>{4, 2}));
  EXPECT_EQ(product.aspect_ratio_conform_policy,
            AspectRatioConformPolicy::kCropAperture);
  EXPECT_EQ(product.depth_of_field, DepthOfField::kDisabled);
  EXPECT_EQ(product.samples_per_pixel, base::quantity::SampleCount(3));
  ASSERT_EQ(product.vars.size(), 1U);
  EXPECT_EQ(product.vars.at(0).name, "color");
  EXPECT_EQ(product.vars.at(0).type, ChannelType::kHalf);
}

// A var that umbra does not render is left out and listed, and the product
// keeps the others. Here umbra renders no primId, and refuses the primvar
// xform as a matrix4d. The var depth renders as float.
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
  const auto converted = ProductsOf(settings, kFrame12, std::nullopt);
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

// The message with which ProductsOf fails `settings`, or "" when it
// converts them.
std::string Refusal(const SettingsDescription& settings) {
  const auto converted = ProductsOf(settings, kFrame12, std::nullopt);
  return converted.has_value() ? std::string()
                               : std::string(converted.error().message());
}

// Settings that a render cannot use fail with a message that names the
// prim and what is wrong. The cases are a product of no orderedVars, of no
// camera, of no var umbra renders and of an empty data window. The last is
// settings of no product and no camera.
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

// A crop narrows each product's window to the pixels it holds, and leaves the
// window of the scene as it is. The crop 2x1+3+1 of the 8 × 4 image is the
// columns 3 and 4 of row 1.
TEST(SettingsProductsTest, ACropNarrowsTheWindow) {
  SettingsDescription settings = OneProduct();
  settings.framing.resolution = {8, 4};
  const auto converted =
      ProductsOf(settings, kFrame12, Crop{.size = {2, 1}, .offset = {3, 1}});
  ASSERT_TRUE(converted.has_value()) << converted.error().message();
  ASSERT_EQ(converted->products.size(), 1U);
  const RenderProduct& product = converted->products.at(0);
  EXPECT_EQ(product.window, (PixelWindow{.first = {3, 1}, .end = {5, 2}}));
  EXPECT_EQ(product.scene_window,
            (PixelWindow{.first = {0, 0}, .end = {8, 4}}));
  EXPECT_TRUE(converted->outside_crop.empty());
}

// Without a crop, the window is the scene's.
TEST(SettingsProductsTest, WithoutACropTheWindowIsTheScenes) {
  const auto converted = ProductsOf(OneProduct(), kFrame12, std::nullopt);
  ASSERT_TRUE(converted.has_value()) << converted.error().message();
  const RenderProduct& product = converted->products.at(0);
  EXPECT_EQ(product.window, product.scene_window);
}

// The crop counts in pixels of the settings' resolution. A product of twice
// that resolution renders the same part of the image with its own pixels.
TEST(SettingsProductsTest, ACropCountsInPixelsOfTheSettings) {
  SettingsDescription settings = OneProduct();
  settings.framing.resolution = {8, 4};
  settings.products.at(0).framing.resolution = {16, 8};
  const auto converted =
      ProductsOf(settings, kFrame12, Crop{.size = {2, 1}, .offset = {3, 1}});
  ASSERT_TRUE(converted.has_value()) << converted.error().message();
  EXPECT_EQ(converted->products.at(0).window,
            (PixelWindow{.first = {6, 2}, .end = {10, 4}}));
}

// A product renders the part that its own data window and the crop both
// cover. The product holds the left half of the image, and the crop the
// columns 2 to 5, so the product renders the columns 2 and 3.
TEST(SettingsProductsTest, AProductRendersThePartThatItsWindowAndTheCropCover) {
  SettingsDescription settings = OneProduct();
  settings.framing.resolution = {8, 4};
  settings.products.at(0).framing.data_window_ndc = {0.0F, 0.0F, 0.5F, 1.0F};
  const auto converted =
      ProductsOf(settings, kFrame12, Crop{.size = {4, 4}, .offset = {2, 0}});
  ASSERT_TRUE(converted.has_value()) << converted.error().message();
  EXPECT_EQ(converted->products.at(0).window,
            (PixelWindow{.first = {2, 0}, .end = {4, 4}}));
}

// A product that the crop leaves without a pixel does not render, and is
// named among those outside the crop. The others render.
TEST(SettingsProductsTest, LeavesOutAProductThatTheCropMisses) {
  SettingsDescription settings = OneProduct();
  settings.framing.resolution = {8, 4};
  settings.products.at(0).framing.data_window_ndc = {0.0F, 0.0F, 0.5F, 1.0F};
  ProductDescription right = Beauty();
  right.path = "/Render/right";
  right.name = "right.$F4.exr";
  right.framing.data_window_ndc = {0.5F, 0.0F, 1.0F, 1.0F};
  settings.products.push_back(right);
  const auto converted =
      ProductsOf(settings, kFrame12, Crop{.size = {2, 2}, .offset = {5, 1}});
  ASSERT_TRUE(converted.has_value()) << converted.error().message();
  ASSERT_EQ(converted->products.size(), 1U);
  EXPECT_EQ(converted->products.at(0).path, "/Render/right");
  EXPECT_THAT(converted->outside_crop,
              ::testing::ElementsAre("/Render/beauty"));
}

// A crop that leaves every product without a pixel is refused, with the crop
// and the resolution named.
TEST(SettingsProductsTest, RefusesACropThatMissesEveryProduct) {
  SettingsDescription settings = OneProduct();
  settings.framing.resolution = {8, 4};
  const auto refused =
      ProductsOf(settings, kFrame12, Crop{.size = {4, 4}, .offset = {8, 0}});
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code(), base::core::ErrorCode::kInvalidArgument);
  EXPECT_EQ(refused.error().message(),
            "render settings /Render/settings: the crop 4x4+8+0 holds no "
            "pixel of any of their products, in their 8x4 image");
}

// umbra keeps the var names that start with "umbra" and an uppercase letter
// for the layers that it adds. A var named umbraDenoise or umbraAnything fails
// the product, with a message that names the var. A var named umbrella is a
// name like any other, and renders.
TEST(SettingsProductsTest, RefusesAVarNamedAsUmbraNamesItsLayers) {
  for (const std::string_view name : {"umbraDenoise", "umbraAnything"}) {
    SettingsDescription reserved = OneProduct();
    reserved.products.at(0).vars.at(0).name = name;
    reserved.products.at(0).vars.at(0).source_name = "color";
    EXPECT_EQ(Refusal(reserved),
              std::format("render product /Render/beauty: render var '{}' has "
                          "a name that umbra keeps for the layers that it "
                          "adds, those that start with umbra and an uppercase "
                          "letter; rename it",
                          name));
  }
  SettingsDescription umbrella = OneProduct();
  umbrella.products.at(0).vars.at(0).name = "umbrella";
  umbrella.products.at(0).vars.at(0).source_name = "color";
  const auto converted = ProductsOf(umbrella, kFrame12, std::nullopt);
  ASSERT_TRUE(converted.has_value()) << converted.error().message();
  ASSERT_EQ(converted->products.at(0).vars.size(), 1U);
  EXPECT_EQ(converted->products.at(0).vars.at(0).name, "umbrella");
}

// A var whose sourceName is "denoised" is a quantity that umbra does not
// know. It is left out, and a product that holds no other var has no var
// that umbra renders.
TEST(SettingsProductsTest, LeavesOutADenoisedVar) {
  SettingsDescription settings = OneProduct();
  settings.products.at(0).vars.push_back({
      .name = "denoised",
      .source_type = "raw",
      .source_name = {},
      .data_type = "color4f",
      .data_type_authored = DataTypeAuthored::kYes,
  });
  const auto converted = ProductsOf(settings, kFrame12, std::nullopt);
  ASSERT_TRUE(converted.has_value()) << converted.error().message();
  ASSERT_EQ(converted->products.at(0).vars.size(), 1U);
  EXPECT_EQ(converted->products.at(0).vars.at(0).name, "color");
  ASSERT_EQ(converted->left_out.size(), 1U);
  EXPECT_EQ(converted->left_out.at(0).what, "denoised");

  SettingsDescription only = OneProduct();
  only.products.at(0).vars.at(0).name = "denoised";
  only.products.at(0).vars.at(0).source_name = {};
  EXPECT_EQ(Refusal(only),
            "render product /Render/beauty has no var umbra renders");
}

// Each conformPolicy token gives its policy, and an empty token gives
// expandAperture, UsdRender's fallback.
TEST(ConformPolicyOfTest, ReadsEachTokenAndFallsBackToExpand) {
  using enum AspectRatioConformPolicy;
  EXPECT_EQ(ConformPolicyOf("cropAperture"), kCropAperture);
  EXPECT_EQ(ConformPolicyOf("adjustApertureWidth"), kAdjustApertureWidth);
  EXPECT_EQ(ConformPolicyOf("adjustApertureHeight"), kAdjustApertureHeight);
  EXPECT_EQ(ConformPolicyOf("adjustPixelAspectRatio"), kAdjustPixelAspectRatio);
  EXPECT_EQ(ConformPolicyOf("expandAperture"), kExpandAperture);
  EXPECT_EQ(ConformPolicyOf(""), kExpandAperture);
}

// The three image tile orders, and their names in umbra:imageTileOrder.
constexpr std::array<std::pair<ImageTileOrder, std::string_view>, 3> kOrders{{
    {ImageTileOrder::kHilbert, "hilbert"},
    {ImageTileOrder::kScanline, "scanline"},
    {ImageTileOrder::kSpiral, "spiral"},
}};

// No value is Hilbert order. Each of the three names gives its order.
TEST(ImageTileOrderOfTest, ReadsTheThreeNamesAndDefaultsToHilbert) {
  EXPECT_EQ(ImageTileOrderOf({}, "/Render/final"), ImageTileOrder::kHilbert);
  for (const auto& [order, name] : kOrders) {
    EXPECT_EQ(ImageTileOrderOf(
                  {.authored = TextAuthored::kText, .text = std::string(name)},
                  "/Render/final"),
              order);
  }
}

// Any other text, or a value of another type, is an error that names the
// prim, the setting and the three values.
TEST(ImageTileOrderOfTest, RefusesAnyOtherValue) {
  for (const AuthoredText& authored :
       {AuthoredText{.authored = TextAuthored::kText, .text = "morton"},
        AuthoredText{.authored = TextAuthored::kText, .text = "Hilbert"},
        AuthoredText{.authored = TextAuthored::kOtherType, .text = {}}}) {
    SCOPED_TRACE(authored.text);
    const auto order = ImageTileOrderOf(authored, "/Render/final");
    ASSERT_FALSE(order.has_value());
    EXPECT_EQ(order.error().code(), base::core::ErrorCode::kInvalidArgument);
    EXPECT_THAT(order.error().message(), HasSubstr("/Render/final"));
    EXPECT_THAT(order.error().message(), HasSubstr("umbra:imageTileOrder"));
    for (const auto& [value, name] : kOrders) {
      EXPECT_THAT(order.error().message(), HasSubstr(name));
    }
  }
}

}  // namespace
}  // namespace umbra::contract::product
