// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests that the coordinator node and the render delegate agree on the render
// products, the image files that a render writes.
//
// Two programs read the same settings. The coordinator node directs the render,
// and the render nodes compute the images. Both need to know each image's size
// and what its pixels hold. Each reads that from the stage in a way of its own:
//
// - the coordinator node reads it without Hydra
//   (include/umbra/coordinator/run/products.h, through
//   include/umbra/base/bridge/usd/render_settings.h). It sizes its films and
//   names its files from that;
// - a render node's render delegate gets it through Hydra, OpenUSD's framework
//   for renderers (Session::synced). The devices render by that.
//
// If the two disagreed, the films that a render node sends would not fit those
// of the coordinator node.
//
// What the test compares. Both sides convert what they read through one
// function (include/umbra/contract/product/settings_products.h). So the test
// does not check the rules again. It compares each product field by field: its
// file, its framing, its data window, its samples per pixel and its vars. The
// coordinator node's file is the render node's, resolved against the directory
// that the coordinator node writes into. The test compares the products at
// several time codes of a stage, as their framing changes over time.

#include <gtest/gtest.h>
#include <pxr/usd/usd/stage.h>

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

#include "stage_render.h"
#include "umbra/base/bridge/usd/render_settings.h"
#include "umbra/base/bridge/usd/stage.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/crop.h"
#include "umbra/contract/product/outputs.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/run/products.h"
#include "umbra/render/frontend/delegate/render_settings.h"
#include "umbra/render/frontend/session/session.h"

namespace umbra::render::frontend::session {
namespace {

// The time codes the stage animates over, each rendered as a frame.
constexpr base::quantity::TimeCode kFirst(1.0);
constexpr base::quantity::TimeCode kLast(3.0);

// An empty scene seen by one camera, through settings of two products:
// - beauty animates its resolution and its data window, the part of the image
//   to render. Between two authored times, OpenUSD holds a resolution, which
//   is of integers, and blends a data window. beauty authors its own framing
//   and samples. It orders a primvar var, which devices leave at 0, and a raw
//   var umbra does not render, which is left out.
// - aux inherits all of the settings' attributes, the camera and the
//   disabled depth of field among them.
constexpr std::string_view kStage = R"usda(#usda 1.0
(
    startTimeCode = 1
    endTimeCode = 3
    metersPerUnit = 0.01
    renderSettingsPrimPath = "/Render/settings"
)

def Camera "camera"
{
    float focalLength = 50
    float horizontalAperture = 36
    float verticalAperture = 36
}

def Scope "Render"
{
    def RenderSettings "settings"
    {
        rel camera = </camera>
        uniform int2 resolution = (8, 8)
        uniform bool disableDepthOfField = true
        int umbra:samplesPerPixel = 2
        rel products = [</Render/beauty>, </Render/aux>]
    }

    def RenderProduct "beauty"
    {
        token productName = "beauty.$F4.exr"
        uniform int2 resolution.timeSamples = {
            1: (8, 8),
            3: (6, 4),
        }
        uniform float4 dataWindowNDC.timeSamples = {
            1: (0, 0, 1, 1),
            3: (0, 0, 0.5, 1),
        }
        uniform float pixelAspectRatio = 2
        uniform token aspectRatioConformPolicy = "cropAperture"
        int umbra:samplesPerPixel = 1
        rel orderedVars = [</Render/color>, </Render/depth>, </Render/st>,
                           </Render/primId>]
    }

    def RenderProduct "aux"
    {
        token productName = "aux.$F4.exr"
        rel orderedVars = </Render/depth>
    }

    def RenderVar "color"
    {
        uniform string sourceName = "color"
    }

    def RenderVar "depth"
    {
        uniform token dataType = "float"
        uniform string sourceName = "depth"
    }

    def RenderVar "st"
    {
        uniform token dataType = "float2"
        uniform token sourceType = "primvar"
    }

    def RenderVar "primId"
    {
        uniform token dataType = "int"
    }
}
)usda";

// The same scene through settings that name no product. A render writes
// their implicit product, framed as the settings are, with their samples.
constexpr std::string_view kImplicitStage = R"usda(#usda 1.0
(
    startTimeCode = 1
    endTimeCode = 3
    metersPerUnit = 0.01
    renderSettingsPrimPath = "/Render/settings"
)

def Camera "camera"
{
    float focalLength = 50
    float horizontalAperture = 36
    float verticalAperture = 36
}

def Scope "Render"
{
    def RenderSettings "settings"
    {
        rel camera = </camera>
        uniform int2 resolution.timeSamples = {
            1: (8, 8),
            3: (6, 4),
        }
        uniform token aspectRatioConformPolicy = "adjustApertureWidth"
        int umbra:samplesPerPixel = 3
    }
}
)usda";

// Expects `committed`, a product the render delegate committed, to equal
// `converted`, as the coordinator node converted it into `directory`.
void ExpectSame(const delegate::RenderProduct& committed,
                const delegate::RenderProduct& converted,
                const std::filesystem::path& directory) {
  EXPECT_EQ(committed.path, converted.path);
  EXPECT_EQ(contract::product::InDirectory(directory.string(), committed.file),
            converted.file);
  EXPECT_EQ(committed.resolution, converted.resolution);
  EXPECT_EQ(committed.pixel_aspect_ratio, converted.pixel_aspect_ratio);
  EXPECT_EQ(committed.aspect_ratio_conform_policy,
            converted.aspect_ratio_conform_policy);
  EXPECT_EQ(committed.data_window_ndc, converted.data_window_ndc);
  EXPECT_EQ(committed.window, converted.window);
  EXPECT_EQ(committed.scene_window, converted.scene_window);
  EXPECT_EQ(committed.motion_blur, converted.motion_blur);
  EXPECT_EQ(committed.depth_of_field, converted.depth_of_field);
  EXPECT_EQ(committed.samples_per_pixel, converted.samples_per_pixel);
  ASSERT_EQ(committed.vars.size(), converted.vars.size());
  for (std::size_t index = 0; index < committed.vars.size(); ++index) {
    const delegate::RenderVar& var = committed.vars.at(index);
    const delegate::RenderVar& other = converted.vars.at(index);
    EXPECT_EQ(var.name, other.name);
    EXPECT_EQ(var.source, other.source);
    EXPECT_EQ(var.source_name, other.source_name);
    EXPECT_EQ(var.type, other.type);
    EXPECT_EQ(var.channels, other.channels);
  }
}

// Renders `usda` at each of its time codes, with `crop` if any. Expects the
// products the render delegate commits at each to be those the coordinator
// node converts.
void ExpectConvertedAlike(
    std::string_view usda,
    const std::optional<contract::product::Crop>& crop = std::nullopt) {
  auto render = StageRender::Open(usda, {}, crop);
  ASSERT_TRUE(render.has_value()) << render.error().message();
  const auto stage = base::bridge::usd::OpenStage((*render)->scene().string());
  ASSERT_TRUE(stage.has_value()) << stage.error().message();
  const std::string scene = (*render)->scene().string();
  const std::string directory = (*render)->directory().string();
  for (base::quantity::TimeCode time_code = kFirst; time_code <= kLast;
       time_code = time_code + base::quantity::TimeCodeInterval(1.0)) {
    SCOPED_TRACE(time_code.Value());
    const auto frame = (*render)->RenderFrame(time_code);
    ASSERT_TRUE(frame.has_value()) << frame.error().message();
    const auto read = base::bridge::usd::ReadRenderSettings(
        **stage, "/Render/settings", time_code,
        {
            .samples = umbra::contract::product::kSamplesPerPixelName,
            .guiding = {},
            .image_tile_order = {},
        });
    ASSERT_TRUE(read.has_value()) << read.error().message();
    const auto converted =
        coordinator::run::ProductsOf(*read, {.scene = scene,
                                             .directory = directory,
                                             .time_code = time_code,
                                             .crop = crop});
    ASSERT_TRUE(converted.has_value()) << converted.error().message();
    const delegate::RenderSettings& committed = (*render)->settings();
    EXPECT_EQ(committed.path, read->path);
    ASSERT_EQ(committed.products.size(), converted->products.size());
    for (std::size_t index = 0; index < converted->products.size(); ++index) {
      ExpectSame(committed.products.at(index), converted->products.at(index),
                 (*render)->directory());
    }
  }
}

// The coordinator node converts the products the render delegate commits, as
// they animate. The case: a stage with two products, at each of its time
// codes.
TEST(RenderSettingsReaderTest, ConvertsWhatTheDelegateCommitsAtEachTimeCode) {
  ExpectConvertedAlike(kStage);
}

// A crop narrows the products that the delegate commits as the coordinator
// node narrows them. The crop 2x2+6+0 is the top right corner of the 8 × 8
// image. beauty holds it at time 1 alone: its data window then shrinks to the
// left half, so the crop leaves it out at times 2 and 3. aux holds it at every
// time.
TEST(RenderSettingsReaderTest,
     CropsWhatTheDelegateCommitsAsTheCoordinatorDoes) {
  ExpectConvertedAlike(
      kStage, contract::product::Crop{.size = {2, 2}, .offset = {6, 0}});
}

// The coordinator node converts the implicit product as the render delegate
// does. The case: settings that name no product.
TEST(RenderSettingsReaderTest, ConvertsTheImplicitProductAsTheDelegateDoes) {
  ExpectConvertedAlike(kImplicitStage);
}

}  // namespace
}  // namespace umbra::render::frontend::session
