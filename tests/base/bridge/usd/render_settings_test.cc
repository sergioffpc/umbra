// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the render settings read without Hydra
// (include/umbra/base/bridge/usd/render_settings.h). The tests check what the
// reader returns against the values that the stage's text authors. A stage
// built in memory holds:
//
// - render products that author some of their framing and inherit the rest
//   from the render settings;
// - an attribute animated over time codes;
// - targets that are not render products or render vars;
// - umbra:samplesPerPixel of every kind, and umbra:imageTileOrder.
//
// The test names the samples' attribute, as the caller does in a render.

#include "umbra/base/bridge/usd/render_settings.h"

#include <gtest/gtest.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/stage.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "umbra/base/bridge/usd/settings_prim.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/time_code.h"

// Defined when ThreadSanitizer instruments the build. OpenUSD registers its
// plugins on oneTBB, through synchronization that TSan cannot see in the
// uninstrumented OpenUSD libraries. So under TSan, OpenUSD's work runs on
// one thread, as in tests/render/frontend/session/stage_render.cc.
#ifdef __has_feature
#if __has_feature(thread_sanitizer)
#include <pxr/base/work/threadLimits.h>
#define UMBRA_RENDER_SETTINGS_TEST_UNDER_TSAN
#endif
#endif

namespace umbra::base::bridge::usd {
namespace {

namespace pxr = PXR_NS;

using ::umbra::base::core::ErrorCode;

// The name of the samples-per-pixel attribute that the reader is given. A
// render gives the same name.
constexpr std::string_view kSamples = "umbra:samplesPerPixel";

// The names the reader is given: the samples per pixel alone.
constexpr SettingNames kNames{
    .samples = kSamples,
    .guiding = {},
    .image_tile_order = {},
};

// Render settings of two render products and a target that is no product.
// beauty authors its camera, its samples and its resolution, animated from
// time code 1 to 3. aux authors only its data window and inherits the rest.
// aux authors its samples as a float.
constexpr std::string_view kStage = R"usda(#usda 1.0
(
    startTimeCode = 1
    endTimeCode = 3
    renderSettingsPrimPath = "/Render/final"
)

def Camera "Main" {}
def Camera "Side" {}
def Xform "NotAProduct" {}

def Scope "Render"
{
    def RenderSettings "final"
    {
        rel camera = </Main>
        uniform int2 resolution = (640, 480)
        uniform float pixelAspectRatio = 2
        uniform bool disableMotionBlur = true
        int umbra:samplesPerPixel = 16
        rel products = [</Render/beauty>, </NotAProduct>, </Render/aux>]
    }

    def RenderProduct "beauty"
    {
        rel camera = </Side>
        token productName = "beauty.####.exr"
        uniform int2 resolution.timeSamples = {
            1: (320, 240),
            3: (160, 120),
        }
        uniform token aspectRatioConformPolicy = "cropAperture"
        int umbra:samplesPerPixel = 4
        rel orderedVars = [</Render/Vars/color>, </NotAProduct>,
                           </Render/Vars/depth>]
    }

    def RenderProduct "aux"
    {
        uniform float4 dataWindowNDC = (0, 0, 0.5, 1)
        float umbra:samplesPerPixel = 2
        rel orderedVars = </Render/Vars/depth>
    }

    def Scope "Vars"
    {
        def RenderVar "color"
        {
            uniform string sourceName = "color"
        }

        def RenderVar "depth"
        {
            uniform token dataType = "float"
            uniform string sourceName = "depth"
        }
    }
}
)usda";

// The stage of the layer `usda`, in memory.
pxr::UsdStageRefPtr StageOf(std::string_view usda) {
#ifdef UMBRA_RENDER_SETTINGS_TEST_UNDER_TSAN
  // The limit is set before OpenUSD's first parallel work, which loads
  // its plugins.
  static const bool kOneThread = [] {
    pxr::WorkSetConcurrencyLimit(1);
    return true;
  }();
  static_cast<void>(kOneThread);
#endif
  const pxr::SdfLayerRefPtr layer = pxr::SdfLayer::CreateAnonymous(".usda");
  EXPECT_TRUE(layer->ImportFromString(std::string(usda)));
  return pxr::UsdStage::Open(layer);
}

// The render settings of kStage at `time_code`. Fails the test when they
// cannot be read.
SettingsPrim SettingsAt(std::optional<base::quantity::TimeCode> time_code) {
  const pxr::UsdStageRefPtr stage = StageOf(kStage);
  auto settings =
      ReadRenderSettings(*stage, "/Render/final", time_code, kNames);
  EXPECT_TRUE(settings.has_value()) << settings.error().message();
  return settings.value_or(SettingsPrim{});
}

// The reader returns the attributes that the render settings author, and
// the fallback for the rest. The prim /Render/final gives its camera,
// resolution, pixel aspect ratio, motion blur and samples. Its conform policy
// and depth of field are the fallbacks.
TEST(RenderSettingsTest, ReadsTheSettingsOwnAttributes) {
  const SettingsPrim settings = SettingsAt(base::quantity::TimeCode(1.0));
  EXPECT_EQ(settings.path, "/Render/final");
  EXPECT_EQ(settings.camera, "/Main");
  EXPECT_EQ(settings.framing.resolution,
            (std::array<std::int32_t, 2>{640, 480}));
  EXPECT_EQ(settings.framing.pixel_aspect_ratio, 2.0F);
  EXPECT_EQ(settings.framing.aspect_ratio_conform_policy, "expandAperture");
  EXPECT_EQ(settings.framing.motion_blur, MotionBlur::kDisabled);
  EXPECT_EQ(settings.framing.depth_of_field, DepthOfField::kEnabled);
  EXPECT_EQ(settings.samples_per_pixel.authored, Authored::kValue);
  EXPECT_EQ(settings.samples_per_pixel.value, 16);
}

// The reader leaves out a target that is not a prim of its type, and keeps
// the order of the rest. The target /NotAProduct is dropped from the products
// and from beauty's vars.
TEST(RenderSettingsTest, LeavesOutTargetsThatAreNotProductsOrVars) {
  const SettingsPrim settings = SettingsAt(base::quantity::TimeCode(1.0));
  ASSERT_EQ(settings.products.size(), 2U);
  EXPECT_EQ(settings.products.at(0).path, "/Render/beauty");
  EXPECT_EQ(settings.products.at(1).path, "/Render/aux");
  ASSERT_EQ(settings.products.at(0).vars.size(), 2U);
  EXPECT_EQ(settings.products.at(0).vars.at(0).path, "/Render/Vars/color");
  EXPECT_EQ(settings.products.at(0).vars.at(1).path, "/Render/Vars/depth");
}

// A render product's own values win over the render settings'. beauty
// keeps its name, camera, resolution, policy and samples.
TEST(RenderSettingsTest, ProductKeepsWhatItAuthors) {
  const SettingsProduct beauty =
      SettingsAt(base::quantity::TimeCode(1.0)).products.at(0);
  EXPECT_EQ(beauty.name, "beauty.####.exr");
  EXPECT_EQ(beauty.camera, "/Side");
  EXPECT_EQ(beauty.framing.resolution, (std::array<std::int32_t, 2>{320, 240}));
  EXPECT_EQ(beauty.framing.aspect_ratio_conform_policy, "cropAperture");
  EXPECT_EQ(beauty.samples_per_pixel.authored, Authored::kValue);
  EXPECT_EQ(beauty.samples_per_pixel.value, 4);
}

// A render product inherits what it does not author from the render
// settings. aux keeps its data window and takes the settings' camera,
// resolution, pixel aspect ratio and motion blur.
TEST(RenderSettingsTest, ProductInheritsWhatItDoesNotAuthor) {
  const SettingsProduct aux =
      SettingsAt(base::quantity::TimeCode(1.0)).products.at(1);
  EXPECT_EQ(aux.name, "");
  EXPECT_EQ(aux.camera, "/Main");
  EXPECT_EQ(aux.framing.resolution, (std::array<std::int32_t, 2>{640, 480}));
  EXPECT_EQ(aux.framing.pixel_aspect_ratio, 2.0F);
  EXPECT_EQ(aux.framing.aspect_ratio_conform_policy, "expandAperture");
  EXPECT_EQ(aux.framing.data_window_ndc,
            (std::array<float, 4>{0.0F, 0.0F, 0.5F, 1.0F}));
  EXPECT_EQ(aux.framing.motion_blur, MotionBlur::kDisabled);
}

// Samples of a type other than int are reported as kOtherType, not read.
// aux authors its samples as a float.
TEST(RenderSettingsTest, SamplesOfAnotherTypeAreAuthoredAsSuch) {
  const SettingsProduct aux =
      SettingsAt(base::quantity::TimeCode(1.0)).products.at(1);
  EXPECT_EQ(aux.samples_per_pixel.authored, Authored::kOtherType);
}

// A render var gives its source and data type, with the schema's fallbacks.
// color takes the fallbacks raw and color3f. depth authors float.
TEST(RenderSettingsTest, VarsGiveTheirSourceAndDataType) {
  const SettingsProduct beauty =
      SettingsAt(base::quantity::TimeCode(1.0)).products.at(0);
  const SettingsVar& color = beauty.vars.at(0);
  EXPECT_EQ(color.name, "color");
  EXPECT_EQ(color.source_type, "raw");
  EXPECT_EQ(color.source_name, "color");
  EXPECT_EQ(color.data_type, "color3f");
  EXPECT_EQ(color.data_type_authored, Authored::kNo);
  const SettingsVar& depth = beauty.vars.at(1);
  EXPECT_EQ(depth.data_type, "float");
  EXPECT_EQ(depth.data_type_authored, Authored::kValue);
}

// The reader evaluates the attributes at the given time code. beauty's
// resolution reads 320 × 240 at time code 2 and 160 × 120 at time code 3.
TEST(RenderSettingsTest, AttributesAreEvaluatedAtTheTimeCode) {
  // OpenUSD holds an integer from one sample to the next, and does not
  // interpolate it.
  EXPECT_EQ(SettingsAt(base::quantity::TimeCode(2.0))
                .products.at(0)
                .framing.resolution,
            (std::array<std::int32_t, 2>{320, 240}));
  EXPECT_EQ(SettingsAt(base::quantity::TimeCode(3.0))
                .products.at(0)
                .framing.resolution,
            (std::array<std::int32_t, 2>{160, 120}));
}

// No time code means the default time. beauty's resolution, which has only
// time samples, reads the fallback 2048 × 1080 there.
TEST(RenderSettingsTest, NoTimeCodeIsTheDefaultTime) {
  // The default time reads no time sample. An attribute with only time
  // samples still counts as authored, so it is not inherited. It gives the
  // schema's fallback.
  EXPECT_EQ(SettingsAt(std::nullopt).products.at(0).framing.resolution,
            (std::array<std::int32_t, 2>{2048, 1080}));
}

// Render settings that name no product have none, and take the fallbacks.
// An empty RenderSettings prim gives no products, 2048 × 1080 and no
// samples.
TEST(RenderSettingsTest, SettingsWithoutProductsHaveNone) {
  const pxr::UsdStageRefPtr stage = StageOf(R"usda(#usda 1.0
def RenderSettings "settings" {}
)usda");
  const auto settings =
      ReadRenderSettings(*stage, "/settings", std::nullopt, kNames);
  ASSERT_TRUE(settings.has_value());
  EXPECT_TRUE(settings->products.empty());
  EXPECT_EQ(settings->framing.resolution,
            (std::array<std::int32_t, 2>{2048, 1080}));
  EXPECT_EQ(settings->samples_per_pixel.authored, Authored::kNo);
}

// A path without a RenderSettings prim fails with kNotFound, and a path
// that is not absolute with kInvalidArgument. A product's path and a
// missing prim's path are not found. "Render" is invalid.
TEST(RenderSettingsTest, NoRenderSettingsPrimIsNotFound) {
  const pxr::UsdStageRefPtr stage = StageOf(kStage);
  EXPECT_EQ(ReadRenderSettings(*stage, "/Render/beauty",
                               base::quantity::TimeCode(1.0), kNames)
                .error()
                .code(),
            ErrorCode::kNotFound);
  EXPECT_EQ(ReadRenderSettings(*stage, "/Render/none",
                               base::quantity::TimeCode(1.0), kNames)
                .error()
                .code(),
            ErrorCode::kNotFound);
  EXPECT_EQ(ReadRenderSettings(*stage, "Render", base::quantity::TimeCode(1.0),
                               kNames)
                .error()
                .code(),
            ErrorCode::kInvalidArgument);
}

// The reader reads the samples from the attribute the caller names, and no
// other. With studio:samples named, the settings give 7, not 16.
TEST(RenderSettingsTest, SamplesAreReadByTheNameGiven) {
  const pxr::UsdStageRefPtr stage = StageOf(R"usda(#usda 1.0
def RenderSettings "settings"
{
    int studio:samples = 7
    int umbra:samplesPerPixel = 16
}
)usda");
  const auto settings = ReadRenderSettings(*stage, "/settings", std::nullopt,
                                           {
                                               .samples = "studio:samples",
                                               .guiding = {},
                                               .image_tile_order = {},
                                           });
  ASSERT_TRUE(settings.has_value());
  EXPECT_EQ(settings->samples_per_pixel.authored, Authored::kValue);
  EXPECT_EQ(settings->samples_per_pixel.value, 7);
}

// The reader reads the switch of path guiding from the attribute the caller
// names: a bool, false here, is kValue with kOff; a float is kOtherType; no
// attribute is kNo; and an empty name reads none.
TEST(RenderSettingsTest, PathGuidingIsReadByTheNameGiven) {
  const pxr::UsdStageRefPtr stage = StageOf(R"usda(#usda 1.0
def RenderSettings "off"
{
    bool umbra:pathGuiding = false
}
def RenderSettings "on"
{
    bool umbra:pathGuiding = true
}
def RenderSettings "float"
{
    float umbra:pathGuiding = 1
}
def RenderSettings "none"
{
}
)usda");
  constexpr std::string_view kGuiding = "umbra:pathGuiding";
  const auto read = [&](std::string_view path, std::string_view name) {
    return ReadRenderSettings(*stage, path, std::nullopt,
                              {
                                  .samples = kSamples,
                                  .guiding = name,
                                  .image_tile_order = {},
                              })
        .value()
        .path_guiding;
  };
  EXPECT_EQ(read("/off", kGuiding).authored, Authored::kValue);
  EXPECT_EQ(read("/off", kGuiding).value, Toggle::kOff);
  EXPECT_EQ(read("/on", kGuiding).value, Toggle::kOn);
  EXPECT_EQ(read("/float", kGuiding).authored, Authored::kOtherType);
  EXPECT_EQ(read("/none", kGuiding).authored, Authored::kNo);
  EXPECT_EQ(read("/off", "").authored, Authored::kNo);
}

// The image tile order is read as a word from the attribute the caller names:
// a token or a string. A value of another type is told apart, and a caller
// that names no attribute reads none.
TEST(RenderSettingsTest, ImageTileOrderIsAWordByTheNameGiven) {
  constexpr std::string_view kOrder = "umbra:imageTileOrder";
  const auto read = [&](std::string_view stage, std::string_view name) {
    return ReadRenderSettings(*StageOf(stage), "/settings", std::nullopt,
                              {
                                  .samples = kSamples,
                                  .guiding = {},
                                  .image_tile_order = name,
                              })
        .value_or(SettingsPrim{})
        .image_tile_order;
  };
  const auto token = read(R"usda(#usda 1.0
def RenderSettings "settings"
{
    uniform token umbra:imageTileOrder = "scanline"
}
)usda",
                          kOrder);
  EXPECT_EQ(token.authored, Authored::kValue);
  EXPECT_EQ(token.value, "scanline");
  const auto text = read(R"usda(#usda 1.0
def RenderSettings "settings"
{
    string umbra:imageTileOrder = "spiral"
}
)usda",
                         kOrder);
  EXPECT_EQ(text.authored, Authored::kValue);
  EXPECT_EQ(text.value, "spiral");
  EXPECT_EQ(read(R"usda(#usda 1.0
def RenderSettings "settings"
{
    int umbra:imageTileOrder = 2
}
)usda",
                 kOrder)
                .authored,
            Authored::kOtherType);
  EXPECT_EQ(read(R"usda(#usda 1.0
def RenderSettings "settings"
{
    uniform token umbra:imageTileOrder = "scanline"
}
)usda",
                 {})
                .authored,
            Authored::kNo);
}

// The time codes are the stage's startTimeCode and endTimeCode. kStage
// authors 1 and 3.
TEST(RenderSettingsTest, TimeCodesAreTheStagesStartAndEnd) {
  const auto time_codes = TimeCodesOf(*StageOf(kStage));
  ASSERT_TRUE(time_codes.has_value());
  EXPECT_EQ(time_codes->start, base::quantity::TimeCode(1.0));
  EXPECT_EQ(time_codes->end, base::quantity::TimeCode(3.0));
}

// A stage that authors one time code uses it as both ends, and a stage
// that authors none has no time codes. endTimeCode = 5 alone gives 5 to 5.
TEST(RenderSettingsTest, OneAuthoredTimeCodeIsBoth) {
  const auto time_codes =
      TimeCodesOf(*StageOf("#usda 1.0\n(endTimeCode = 5)\n"));
  ASSERT_TRUE(time_codes.has_value());
  EXPECT_EQ(time_codes->start, base::quantity::TimeCode(5.0));
  EXPECT_EQ(time_codes->end, base::quantity::TimeCode(5.0));
  EXPECT_FALSE(TimeCodesOf(*StageOf("#usda 1.0\n")).has_value());
}

// The settings path is the given one, else the stage's
// renderSettingsPrimPath, else none. A relative path fails with
// kInvalidArgument.
TEST(RenderSettingsTest, SettingsPathIsTheGivenOneOrTheStages) {
  const pxr::UsdStageRefPtr stage = StageOf(kStage);
  EXPECT_EQ(SettingsPathOf(*stage, "/Render/other"), "/Render/other");
  EXPECT_EQ(SettingsPathOf(*stage, ""), "/Render/final");
  EXPECT_EQ(SettingsPathOf(*StageOf("#usda 1.0\n"), ""), std::nullopt);
  EXPECT_EQ(SettingsPathOf(*stage, "Render/final").error().code(),
            ErrorCode::kInvalidArgument);
}

// Render settings in two scopes: "final" in one, "draft" in both.
constexpr std::string_view kTwoScopes = R"usda(#usda 1.0
(
    renderSettingsPrimPath = "/Render/final"
)

def Scope "Render"
{
    def RenderSettings "final" {}
    def RenderSettings "draft" {}
}

def Scope "Shot"
{
    def RenderSettings "draft" {}
    def Xform "preview" {}
}
)usda";

// A name gives the path of the one RenderSettings prim it names, wherever
// it is. No name gives the stage's renderSettingsPrimPath.
TEST(RenderSettingsTest, ANameGivesThePathOfItsSettings) {
  const pxr::UsdStageRefPtr stage = StageOf(kTwoScopes);
  EXPECT_EQ(SettingsPathNamed(*stage, "final"), "/Render/final");
  EXPECT_EQ(SettingsPathNamed(*stage, ""), "/Render/final");
  EXPECT_EQ(SettingsPathNamed(*StageOf("#usda 1.0\n"), ""), std::nullopt);
}

// A name that no RenderSettings prim has fails, and lists the names the
// stage's settings have. An Xform of that name is no RenderSettings prim.
TEST(RenderSettingsTest, AMissingNameListsTheSettingsNames) {
  const auto missing = SettingsPathNamed(*StageOf(kTwoScopes), "preview");
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(missing.error().message().contains("'preview'"))
      << missing.error().message();
  EXPECT_TRUE(missing.error().message().contains("final, draft, draft"))
      << missing.error().message();
  const auto none = SettingsPathNamed(*StageOf("#usda 1.0\n"), "final");
  ASSERT_FALSE(none.has_value());
  EXPECT_TRUE(none.error().message().ends_with("none"))
      << none.error().message();
}

// A name that several RenderSettings prims have fails, and lists their
// paths.
TEST(RenderSettingsTest, ASharedNameListsTheSettingsPaths) {
  const auto shared = SettingsPathNamed(*StageOf(kTwoScopes), "draft");
  ASSERT_FALSE(shared.has_value());
  EXPECT_EQ(shared.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(shared.error().message().contains("/Render/draft, /Shot/draft"))
      << shared.error().message();
}

}  // namespace
}  // namespace umbra::base::bridge::usd
