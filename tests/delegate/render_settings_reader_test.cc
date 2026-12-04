// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render settings read without Hydra
// (include/umbra/ext/usd/render_settings.h) against those the render
// delegate commits through Hydra (Session::settings), at several time
// codes of a stage whose products animate their framing: a coordinator
// that reads them the first way sizes its films and names its products as
// the render nodes, which read them the second way, render them.
//
// Each product the delegate commits is compared with the one the reader
// gives at the same time code: its file, its framing, its samples per pixel
// (its own, else the settings', else 64) and its vars, their names and
// channel types (float for an authored dataType of float precision, half
// otherwise).

#include <gtest/gtest.h>
#include <pxr/usd/usd/stage.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "stage_render.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/delegate/session.h"
#include "umbra/ext/usd/render_settings.h"
#include "umbra/ext/usd/settings_prim.h"
#include "umbra/ext/usd/stage.h"
#include "umbra/render/outputs.h"

namespace umbra::delegate {
namespace {

// The time codes the stage animates over, each rendered as a frame.
constexpr double kFirst = 1.0;
constexpr double kLast = 3.0;

// An empty scene seen by one camera, through settings of two products:
// beauty animates its resolution (held from sample to sample, an integer)
// and its data window (interpolated) and authors its own framing and
// samples; aux inherits all of the settings', the camera and the
// disabled depth of field among them.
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
        rel orderedVars = [</Render/color>, </Render/depth>]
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
}
)usda";

// The conform policy a conformPolicy token names.
AspectRatioConformPolicy PolicyOf(std::string_view token) {
  using enum AspectRatioConformPolicy;
  if (token == "cropAperture") {
    return kCropAperture;
  }
  if (token == "adjustApertureWidth") {
    return kAdjustApertureWidth;
  }
  if (token == "adjustApertureHeight") {
    return kAdjustApertureHeight;
  }
  if (token == "adjustPixelAspectRatio") {
    return kAdjustPixelAspectRatio;
  }
  return kExpandAperture;
}

// Expects `committed`, a product the delegate committed at `time_code`, to
// be `read`, as the reader gave it with its settings, `settings`.
void ExpectSame(const RenderProduct& committed,
                const ext::usd::SettingsProduct& read,
                const ext::usd::SettingsPrim& settings, double time_code) {
  // A render node names a product by its productName, its frame expanded:
  // the coordinator resolves where it writes it.
  EXPECT_EQ(committed.file, render::ExpandFrame(read.name, time_code));
  EXPECT_EQ(committed.resolution, read.framing.resolution);
  EXPECT_EQ(committed.pixel_aspect_ratio, read.framing.pixel_aspect_ratio);
  EXPECT_EQ(committed.aspect_ratio_conform_policy,
            PolicyOf(read.framing.aspect_ratio_conform_policy));
  EXPECT_EQ(committed.data_window_ndc, read.framing.data_window_ndc);
  EXPECT_EQ(committed.motion_blur == MotionBlur::kDisabled,
            read.framing.motion_blur == ext::usd::MotionBlur::kDisabled);
  EXPECT_EQ(committed.depth_of_field == DepthOfField::kDisabled,
            read.framing.depth_of_field == ext::usd::DepthOfField::kDisabled);
  std::int32_t samples = 64;
  if (settings.samples_per_pixel.authored == ext::usd::Authored::kValue) {
    samples = settings.samples_per_pixel.value;
  }
  if (read.samples_per_pixel.authored == ext::usd::Authored::kValue) {
    samples = read.samples_per_pixel.value;
  }
  EXPECT_EQ(committed.samples_per_pixel, static_cast<std::uint32_t>(samples));
  ASSERT_EQ(committed.vars.size(), read.vars.size());
  for (std::size_t index = 0; index < read.vars.size(); ++index) {
    const ext::usd::SettingsVar& var = read.vars.at(index);
    EXPECT_EQ(committed.vars.at(index).name, var.name);
    const bool full = var.data_type_authored == ext::usd::Authored::kValue &&
                      var.data_type == "float";
    EXPECT_EQ(committed.vars.at(index).type,
              full ? ChannelType::kFloat : ChannelType::kHalf);
  }
}

TEST(RenderSettingsReaderTest, ReadsWhatTheDelegateCommitsAtEachTimeCode) {
  auto render = StageRender::Open(kStage);
  ASSERT_TRUE(render.has_value()) << render.error().message();
  const auto stage = ext::usd::OpenStage((*render)->scene().string());
  ASSERT_TRUE(stage.has_value()) << stage.error().message();
  for (double time_code = kFirst; time_code <= kLast; time_code += 1.0) {
    SCOPED_TRACE(time_code);
    const auto frame = (*render)->RenderFrame(time_code);
    ASSERT_TRUE(frame.has_value()) << frame.error().message();
    const auto read =
        ext::usd::ReadRenderSettings(**stage, "/Render/settings", time_code);
    ASSERT_TRUE(read.has_value()) << read.error().message();
    const RenderSettings& committed = (*render)->session().settings();
    EXPECT_EQ(committed.path, read->path);
    ASSERT_EQ(committed.products.size(), read->products.size());
    for (std::size_t index = 0; index < read->products.size(); ++index) {
      ExpectSame(committed.products.at(index), read->products.at(index), *read,
                 time_code);
    }
  }
}

}  // namespace
}  // namespace umbra::delegate
