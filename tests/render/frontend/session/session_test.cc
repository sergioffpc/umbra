// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests a render end to end (include/umbra/render/frontend/session/session.h).
// Each test takes a USD stage through these steps
// (tests/render/frontend/session/stage_render.h):
//
// 1. The test writes the stage as text, and opens it in a Session on cpu0.
// 2. The session syncs the stage through Hydra. It commits the stage's
//    geometry, materials and camera to the device.
// 3. The render task renders the stage. It hands out every pass at once,
//    and keeps the film whole.
//
// Each test of one frame compares the buffers with a value derived from
// the scene alone, by geometry or by symmetry. It never compares with an
// image that an earlier render gave.
//
// The tests of an edit render a frame, edit the stage, and render the next
// frame. The session syncs only what the edit changed. The device applies
// that change, as a change set, to the render data it holds
// (docs/adr/0013-devices-render-from-their-own-memory.md). The test
// compares that frame with a render of the edited stage from scratch, which
// builds the render data whole. The two agree up to rounding, whatever the
// scene looks like. Each kind of edit has a test:
//
// - a light moved;
// - a material's parameter changed;
// - a mesh's transform changed;
// - a prim added and one removed.
//
// A pixel holds the mean over its samples. Each sample is a camera ray
// traced to its first hit (include/umbra/contract/film/film_layout.h):
//
// - The color var holds the direct light the ray carries, in CIE XYZ. It
//   is black where the ray meets nothing, unless a dome shows there.
// - The albedo var holds the base color of what the ray meets.
// - The depth var holds the distance along the ray, in meters.
// - The normal var holds the geometric normal at the hit, facing the ray.
//
// The pixel filter spreads a pixel's samples over the pixel. It is a
// Blackman-Harris window 1.5 pixels wide, so 0.75 pixels on each side of
// the pixel's center (include/umbra/render/backend/pixel/pixel_filter.h).
//
// Other tests check what the sync makes of the stage:
//
// - A face authored as a hole is left out.
// - Meshes of a broken topology are left out.
// - A point instancer places each copy at its own distance. It blurs a copy
//   that moves.
// - Motion blur averages a moving edge over the shutter. Each pixel takes
//   the part of the shutter for which the edge covers it.
// - A point light, a parallel distant light, the sun and a dome each light
//   the plane as their units say. A ray that meets nothing sees the dome.
// - A light whose IES profile is broken warns, and renders without the
//   profile.
// - A dome whose texture does not resolve warns, and renders without the
//   texture.
// - A var that umbra does not render is left out with a warning.
// - The debug lines of the USD component break down the load, the sync and
//   the commit of a stage that holds every kind of prim. Its only warnings
//   are about the lights that no device samples as authored.
//
// One more test checks the delegate's edge. An exception thrown inside
// OpenUSD, while the render plan is read, comes back as an error. It does
// not pass through the caller, which is built without exceptions.
//
// The stages are in centimeters (metersPerUnit = 0.01). So every distance
// that the buffers hold, in meters, checks the conversion from the stage's
// units too. The camera sits at the origin and looks down -Z. The stages of
// one frame render 9 × 9 pixels. An odd resolution puts the center of the
// middle column, column 4, on the camera's axis.

#include <gtest/gtest.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/notice.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/tf/weakBase.h>
#include <pxr/base/tf/weakPtr.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/types.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/common.h>
#include <pxr/usd/usd/notice.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "diagnostics_capture.h"
#include "form_factors.h"
#include "spectral_noise.h"
#include "stage_render.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/render/backend/spectrum/uplift.h"

namespace umbra::render::frontend::session {
namespace {

namespace pxr = PXR_NS;

// The pixels across and down.
constexpr std::size_t kResolution = 9;
// The column whose center lies on the camera's axis.
constexpr std::size_t kMiddle = kResolution / 2;
// How far the plane lies in front of the camera, in the stage's
// centimeters and in meters.
constexpr double kDistanceUnits = 250.0;
constexpr float kDistance = 2.5F;
// The plane's diffuseColor, a neutral gray: ρ in every channel.
constexpr float kAlbedo = 0.5F;
// The floats a color var's pixel takes: RGBA.
constexpr std::size_t kColorChannels = 4;
// The floats a normal var's pixel takes.
constexpr std::size_t kNormalChannels = 3;
// The pinhole camera's focal length and square aperture, in tenths of a
// stage unit, as UsdGeomCamera authors them. Only their ratio matters.
constexpr double kFocalLength = 50.0;
constexpr double kAperture = 20.0;

// What the camera projects with.
enum class Projection : std::uint8_t {
  // Rays parallel to the camera's axis.
  kOrthographic,
  // Rays through the center of the camera's lens: a pinhole.
  kPerspective,
};

// Returns a stage of one camera, of `projection`, and a gray plane across
// its view. The plane lies at kDistanceUnits and faces the camera. It spans
// x from `plane_left` to 1000 units, and y from -1000 to 1000. With no
// `plane_left`, the stage has no plane. `light`, the text of a light's
// prim, joins the world. The settings render the color, albedo, normal and
// depth vars at `samples` samples per pixel.
std::string StageText(Projection projection, std::optional<double> plane_left,
                      int samples, std::string_view light = {}) {
  const std::string plane = plane_left.has_value()
                                ? std::format(R"(
    def Mesh "plane" (prepend apiSchemas = ["MaterialBindingAPI"])
    {{
        rel material:binding = </World/gray>
        uniform bool doubleSided = 1
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [({0}, -1000, -{1}), (1000, -1000, -{1}),
                            (1000, 1000, -{1}), ({0}, 1000, -{1})]
    }})",
                                              *plane_left, kDistanceUnits)
                                : std::string();
  return std::format(
      R"(#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 0.01
    upAxis = "Y"
    renderSettingsPrimPath = "/Render/settings"
)

def Xform "World"
{{
    def Camera "camera"
    {{
        token projection = "{0}"
        float focalLength = {1}
        float horizontalAperture = {2}
        float verticalAperture = {2}
        float2 clippingRange = (1, 100000)
    }}

    def Material "gray"
    {{
        token outputs:surface.connect = </World/gray/surface.outputs:surface>
        def Shader "surface"
        {{
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor = ({3}, {3}, {3})
            float inputs:roughness = 1
            token outputs:surface
        }}
    }}
{4}
{7}
}}

def Scope "Render"
{{
    def RenderSettings "settings"
    {{
        rel camera = </World/camera>
        int2 resolution = ({5}, {5})
        int umbra:samplesPerPixel = {6}
        rel products = </Render/product>
    }}

    def RenderProduct "product"
    {{
        token productName = "product.exr"
        rel orderedVars = [</Render/color>, </Render/albedo>,
                           </Render/normal>, </Render/depth>]
    }}

    def RenderVar "color"
    {{
        uniform string sourceName = "color"
    }}
    def RenderVar "albedo"
    {{
        uniform string sourceName = "albedo"
    }}
    def RenderVar "normal"
    {{
        uniform string sourceName = "normal"
    }}
    def RenderVar "depth"
    {{
        uniform string sourceName = "depth"
    }}
}}
)",
      projection == Projection::kOrthographic ? "orthographic" : "perspective",
      kFocalLength, kAperture, kAlbedo, plane, kResolution, samples, light);
}

// Returns the stage rendered once, at the default time. Fails the test, and
// returns null, when the stage does not open or render.
std::unique_ptr<StageRender> Rendered(std::string_view usda) {
  auto render = StageRender::Open(usda);
  if (!render.has_value()) {
    ADD_FAILURE() << render.error().message();
    return nullptr;
  }
  const auto frame = (*render)->RenderFrame();
  if (!frame.has_value()) {
    ADD_FAILURE() << frame.error().message();
    return nullptr;
  }
  return std::move(*render);
}

// Returns a copy of the pixels of the var named `var` of the render's first
// product, to read with bounds checked.
std::vector<float> PixelsOf(const StageRender& render, std::string_view var) {
  const std::span<const float> pixels = render.Pixels(var);
  return {pixels.begin(), pixels.end()};
}

// Returns the index of the pixel at `column` and `row`, in a buffer of
// `channels` floats per pixel. The buffer holds the pixels row by row from
// the top left.
std::size_t IndexOf(std::size_t column, std::size_t row, std::size_t channels) {
  return ((row * kResolution) + column) * channels;
}

// A plane that fills an orthographic view holds the plane's values in
// every pixel, up to rounding. Every ray meets the plane at the same
// distance and with the same normal. So every sample of every pixel is the
// same, except for the wavelengths it sees the color at. Each value comes
// from the scene:
//
// - The albedo is the diffuseColor, ρ, a neutral gray. Any conversion into
//   ACEScg leaves it as it is, since a change of RGB primaries keeps white
//   white.
// - The depth is the plane's distance, 250 cm, so 2.5 m.
// - The normal is the plane's, +Z, which faces rays going down -Z.
// - The color is black, since the stage has no light.
TEST(SessionTest,
     PlaneFillingAnOrthographicViewShowsItsAlbedoDistanceAndNormal) {
  const auto render =
      Rendered(StageText(Projection::kOrthographic, -1000.0, 4));
  ASSERT_NE(render, nullptr);
  const std::vector<float> color = PixelsOf(*render, "color");
  const std::vector<float> albedo = PixelsOf(*render, "albedo");
  const std::vector<float> normal = PixelsOf(*render, "normal");
  const std::vector<float> depth = PixelsOf(*render, "depth");
  constexpr std::size_t kPixels = kResolution * kResolution;
  ASSERT_EQ(color.size(), kPixels * kColorChannels);
  ASSERT_EQ(albedo.size(), kPixels * kNormalChannels);
  ASSERT_EQ(normal.size(), kPixels * kNormalChannels);
  ASSERT_EQ(depth.size(), kPixels);
  constexpr float kRounding = 1e-5F;
  for (std::size_t pixel = 0; pixel < kPixels; ++pixel) {
    for (std::size_t channel = 0; channel < 3; ++channel) {
      EXPECT_EQ(color.at((pixel * kColorChannels) + channel), 0.0F);
      EXPECT_NEAR(albedo.at((pixel * kNormalChannels) + channel), kAlbedo,
                  kRounding);
    }
    EXPECT_FLOAT_EQ(color.at((pixel * kColorChannels) + 3), 1.0F);
    EXPECT_NEAR(depth.at(pixel), kDistance, kDistance * kRounding);
    EXPECT_NEAR(normal.at(pixel * kNormalChannels), 0.0F, kRounding);
    EXPECT_NEAR(normal.at((pixel * kNormalChannels) + 1), 0.0F, kRounding);
    EXPECT_NEAR(normal.at((pixel * kNormalChannels) + 2), 1.0F, kRounding);
  }
}

// A plane under a rect light has the luminance of the light's form factor.
// This checks what the sync makes of a light: its units, its terms, its
// place and the side it emits from.
//
// The rect light is 1 m by 0.6 m, 1 m in front of the plane, beside the
// view. Its intensity is 2 nits and its exposure 1 stop. So its luminance
// is L = 4 nits. It spans 0.3 to 1.3 m along X, and -0.3 to 0.3 m along Y.
// Its form factor F, from the point the camera looks at, is twice the
// difference of two rects with a corner on the light's axis
// (tests/render/backend/integrator/form_factors.h). The plane has this
// luminance:
//
//   ρ · L · F
TEST(SessionTest, PlaneUnderARectLightHasTheLightOfItsFormFactor) {
  constexpr int kSamples = 4096;
  const auto render =
      Rendered(StageText(Projection::kOrthographic, -1000.0, kSamples, R"(
    def RectLight "light"
    {
        float inputs:width = 100
        float inputs:height = 60
        float inputs:intensity = 2
        float inputs:exposure = 1
        double3 xformOp:translate = (80, 0, -150)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    })"));
  ASSERT_NE(render, nullptr);
  const std::vector<float> color = PixelsOf(*render, "color");
  constexpr std::size_t kPixels = kResolution * kResolution;
  ASSERT_EQ(color.size(), kPixels * kColorChannels);
  double luminance = 0.0;
  for (std::size_t pixel = 0; pixel < kPixels; ++pixel) {
    luminance += static_cast<double>(color.at((pixel * kColorChannels) + 1));
  }
  luminance /= static_cast<double>(kPixels);

  using backend::integrator::testing::FactorOfRectCorner;
  const double factor =
      2.0 * (FactorOfRectCorner(1.3, 0.3) - FactorOfRectCorner(0.3, 0.3));
  const double noise = backend::integrator::testing::NoiseOf(
                           {.rgb = {1.0F, 1.0F, 1.0F}},
                           backend::spectrum::SpectralKind::kIlluminant)
                           .deviations.at(1);
  // One sample is at most A / (π d²), for an area of 0.6 m² at 1 m or more.
  EXPECT_NEAR(luminance / (4.0 * static_cast<double>(kAlbedo)), factor,
              backend::integrator::testing::FactorTolerance(
                  factor, {
                              .largest = 0.6 / std::numbers::pi,
                              .spectral_deviation = noise,
                              .count = static_cast<double>(kSamples * kPixels),
                          }));
}

// Returns the mean luminance Y over every pixel of the render's color var.
double MeanLuminanceOf(const StageRender& render) {
  const std::vector<float> color = PixelsOf(render, "color");
  constexpr std::size_t kPixels = kResolution * kResolution;
  EXPECT_EQ(color.size(), kPixels * kColorChannels);
  double luminance = 0.0;
  for (std::size_t pixel = 0; pixel < kPixels; ++pixel) {
    luminance += static_cast<double>(color.at((pixel * kColorChannels) + 1));
  }
  return luminance / static_cast<double>(kPixels);
}

// How far the mean luminance of `samples` samples per pixel may lie from
// `expected`. `largest` bounds one sample's luminance. The wavelengths add
// the spread of white light (tests/render/backend/integrator/form_factors.h).
double LuminanceTolerance(double expected, double largest, int samples) {
  const double noise = backend::integrator::testing::NoiseOf(
                           {.rgb = {1.0F, 1.0F, 1.0F}},
                           backend::spectrum::SpectralKind::kIlluminant)
                           .deviations.at(1);
  return backend::integrator::testing::FactorTolerance(
      expected, {
                    .largest = largest,
                    .spectral_deviation = noise,
                    .count = static_cast<double>(samples) *
                             static_cast<double>(kResolution * kResolution),
                });
}

// A sphere light treated as a point lights the plane as a point does. This
// checks that the sync reads treatAsPoint, and the point's intensity.
//
// The sphere's radius is 10 cm and its intensity 2 nits. As a point, its
// intensity is J = L π r² = 0.02π cd. It lies 1 m in front of the plane, on
// the camera's axis, and no camera ray meets it. The plane faces it, so the
// plane receives E = J / d² lux, and has the luminance ρ E / π.
TEST(SessionTest, PlaneUnderAPointLightHasTheLightOfItsIntensity) {
  constexpr int kSamples = 256;
  const auto render =
      Rendered(StageText(Projection::kOrthographic, -1000.0, kSamples, R"(
    def SphereLight "bulb"
    {
        float inputs:radius = 10
        float inputs:intensity = 2
        bool treatAsPoint = 1
        double3 xformOp:translate = (0, 0, -150)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    })"));
  ASSERT_NE(render, nullptr);
  const double expected = static_cast<double>(kAlbedo) * 0.02;
  EXPECT_NEAR(MeanLuminanceOf(*render), expected,
              LuminanceTolerance(expected, expected, kSamples));
}

// A distant light of angle 0 shining down on the plane gives it its
// intensity in lux, E = 2. The plane has the luminance ρ E / π.
TEST(SessionTest, PlaneUnderAParallelDistantLightHasItsIlluminance) {
  constexpr int kSamples = 256;
  const auto render =
      Rendered(StageText(Projection::kOrthographic, -1000.0, kSamples, R"(
    def DistantLight "sun"
    {
        float inputs:angle = 0
        float inputs:intensity = 2
    })"));
  ASSERT_NE(render, nullptr);
  const double expected =
      static_cast<double>(kAlbedo) * 2.0 * std::numbers::inv_pi;
  EXPECT_NEAR(MeanLuminanceOf(*render), expected,
              LuminanceTolerance(expected, expected, kSamples));
}

// A normalized distant light of the sun's angle, 0.53°, gives a plane that
// faces it its intensity in lux, whatever its angle. Its directions are
// drawn over its cone, and weighed against the BSDF's.
TEST(SessionTest, PlaneUnderTheSunHasItsIlluminance) {
  constexpr int kSamples = 256;
  const auto render =
      Rendered(StageText(Projection::kOrthographic, -1000.0, kSamples, R"(
    def DistantLight "sun"
    {
        float inputs:intensity = 2
        bool inputs:normalize = 1
    })"));
  ASSERT_NE(render, nullptr);
  const double expected =
      static_cast<double>(kAlbedo) * 2.0 * std::numbers::inv_pi;
  EXPECT_NEAR(MeanLuminanceOf(*render), expected,
              LuminanceTolerance(expected, 1.01 * expected, kSamples));
}

// A plane under a dome of L nits sees the dome over its whole hemisphere. It
// receives π L lux, and has the luminance ρ L. Light drawn from the dome and
// directions drawn by the BSDF share the estimate by multiple importance
// sampling. One sample is at most 4 ρ L: a direction drawn from the dome,
// straight up, of density 1/(4π) for half the weight.
TEST(SessionTest, PlaneUnderADomeHasTheDomesLuminanceTimesItsAlbedo) {
  constexpr int kSamples = 1024;
  const auto render =
      Rendered(StageText(Projection::kOrthographic, -1000.0, kSamples, R"(
    def DomeLight "sky"
    {
        float inputs:intensity = 0.8
    })"));
  ASSERT_NE(render, nullptr);
  const double expected = static_cast<double>(kAlbedo) * 0.8;
  EXPECT_NEAR(MeanLuminanceOf(*render), expected,
              LuminanceTolerance(expected, 4.0 * expected, kSamples));
}

// A camera ray that meets nothing sees the dome. With no plane, every pixel
// has the dome's luminance.
TEST(SessionTest, AnEmptyViewShowsTheDome) {
  constexpr int kSamples = 16;
  const auto render =
      Rendered(StageText(Projection::kOrthographic, std::nullopt, kSamples, R"(
    def DomeLight "sky"
    {
        float inputs:intensity = 0.8
    })"));
  ASSERT_NE(render, nullptr);
  EXPECT_NEAR(MeanLuminanceOf(*render), 0.8,
              LuminanceTolerance(0.8, 0.8, kSamples));
}

// The stage of a plane under a dome, seen by a camera whose own
// `attributes` are added, such as its exposure.
std::string DomeStageSeenWith(std::string_view attributes) {
  std::string stage = StageText(Projection::kOrthographic, -1000.0, 16, R"(
    def DomeLight "sky"
    {
        float inputs:intensity = 0.8
    })");
  const std::string_view clipping = "float2 clippingRange = (1, 100000)";
  const std::size_t at = stage.find(clipping);
  EXPECT_NE(at, std::string::npos);
  stage.insert(at + clipping.size(), std::format("\n        {}", attributes));
  return stage;
}

// Expects each of `exposed` to be `scale` times the same float of `plain`,
// up to the rounding of the product.
void ExpectScaled(std::span<const float> exposed, std::span<const float> plain,
                  float scale) {
  ASSERT_EQ(exposed.size(), plain.size());
  for (std::size_t index = 0; index < plain.size(); ++index) {
    EXPECT_FLOAT_EQ(exposed[index], scale * plain[index]) << index;
  }
}

// A camera's physical exposure scales the light that reaches the film. An
// exposure of 1 stop doubles every pixel's light, sample for sample. The
// alpha, the albedo, the depth and the normal hold no light, and stay as
// they are.
TEST(SessionTest, TheCamerasExposureScalesTheLightAndNothingElse) {
  const auto plain = Rendered(DomeStageSeenWith(""));
  const auto exposed = Rendered(DomeStageSeenWith("float exposure = 1"));
  ASSERT_NE(plain, nullptr);
  ASSERT_NE(exposed, nullptr);
  const std::vector<float> color = PixelsOf(*plain, "color");
  const std::vector<float> exposed_color = PixelsOf(*exposed, "color");
  ASSERT_EQ(exposed_color.size(), color.size());
  for (std::size_t index = 0; index < color.size(); ++index) {
    const float scale = index % kColorChannels == 3 ? 1.0F : 2.0F;
    EXPECT_FLOAT_EQ(exposed_color.at(index), scale * color.at(index)) << index;
  }
  EXPECT_GT(color.at(1), 0.0F);
  for (const std::string_view var : {"albedo", "normal", "depth"}) {
    ExpectScaled(exposed->Pixels(var), plain->Pixels(var), 1.0F);
  }
}

// An exposure f-stop of 0 makes the exposure scale infinite. The camera
// renders at a scale of 1, with one warning that names the camera and the
// attribute.
TEST(SessionTest, AnExposureFStopOfZeroWarnsAndRendersUnexposed) {
  const auto plain = Rendered(DomeStageSeenWith(""));
  ASSERT_NE(plain, nullptr);
  auto render =
      StageRender::Open(DomeStageSeenWith("float exposure:fStop = 0"));
  ASSERT_TRUE(render.has_value()) << render.error().message();
  const base::diagnostic::testing::LogCapture logged;
  const auto frame = (*render)->RenderFrame();
  const std::string lines = logged.Text();
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  EXPECT_EQ(logged.CountAt(base::diagnostic::LogLevel::kWarning), 1U) << lines;
  EXPECT_TRUE(lines.contains("/World/camera")) << lines;
  EXPECT_TRUE(lines.contains("exposure:fStop")) << lines;
  ExpectScaled((*render)->Pixels("color"), plain->Pixels("color"), 1.0F);
}

// A sample that is not finite is dropped whole, before the film takes it.
// The plane's base color is NaN, so every sample that meets it is. Every
// ray meets the plane, so the device drops every sample, and counts them.
// No pixel keeps a sample: each holds the zeros of none, and nothing of the
// NaN.
TEST(SessionTest, ASampleThatIsNotFiniteIsDroppedAndCounted) {
  constexpr int kSamples = 4;
  std::string stage = StageText(Projection::kOrthographic, -1000.0, kSamples);
  const std::string gray =
      std::format("color3f inputs:diffuseColor = ({0}, {0}, {0})", kAlbedo);
  const std::size_t at = stage.find(gray);
  ASSERT_NE(at, std::string::npos);
  stage.replace(at, gray.size(),
                "color3f inputs:diffuseColor = (nan, 0.5, 0.5)");
  const auto render = Rendered(stage);
  ASSERT_NE(render, nullptr);
  for (const std::string_view var : {"color", "albedo", "normal", "depth"}) {
    for (const float value : render->Pixels(var)) {
      EXPECT_TRUE(value == 0.0F || value == 1.0F) << var << ": " << value;
    }
  }
  const contract::metric::FrameStatistics& statistics =
      render->session().statistics();
  ASSERT_EQ(statistics.products.size(), 1U);
  const std::vector<contract::metric::DeviceRenderStatistics>& devices =
      statistics.products.front().render.devices;
  ASSERT_EQ(devices.size(), 1U);
  EXPECT_EQ(devices.front().dropped_samples.Value(),
            kResolution * kResolution * kSamples);
}

// A stage that names no RenderSettings prim is refused, when the caller
// gives none either. The error uses the render's wording, which says how to
// name one.
TEST(SessionTest, AStageThatNamesNoSettingsIsRefused) {
  const auto opened = StageRender::Open("#usda 1.0\n");
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code(), base::core::ErrorCode::kInvalidArgument);
  EXPECT_EQ(opened.error().message(), contract::product::kNoSettingsMessage);
}

// An empty view is black and infinitely far. Every ray meets nothing. So
// every pixel is black, with an alpha of 1, and at an infinite depth.
TEST(SessionTest, EmptyViewIsBlackAndInfinitelyFar) {
  const auto render =
      Rendered(StageText(Projection::kOrthographic, std::nullopt, 4));
  ASSERT_NE(render, nullptr);
  const std::vector<float> color = PixelsOf(*render, "color");
  const std::vector<float> depth = PixelsOf(*render, "depth");
  ASSERT_EQ(depth.size(), kResolution * kResolution);
  for (std::size_t pixel = 0; pixel < depth.size(); ++pixel) {
    EXPECT_EQ(color.at(pixel * kColorChannels), 0.0F);
    EXPECT_EQ(color.at((pixel * kColorChannels) + 1), 0.0F);
    EXPECT_EQ(color.at((pixel * kColorChannels) + 2), 0.0F);
    EXPECT_EQ(color.at((pixel * kColorChannels) + 3), 1.0F);
    EXPECT_EQ(depth.at(pixel), std::numeric_limits<float>::infinity());
  }
}

// An edge through the pixel centers covers half of each pixel. The test
// uses an orthographic camera. A plane's edge runs down the camera's axis,
// x = 0, through the centers of the middle column's pixels. The pixel
// filter is symmetric about a pixel's center. So a sample falls on the
// plane's side with probability exactly 1/2. The middle column's albedo is
// the mean of the base colors its samples meet. It is the Monte Carlo
// estimate of ρ/2.
//
// Each sample is ρ or 0: a Bernoulli variable of p = 1/2, scaled by ρ. Its
// variance and the standard deviation of a mean of N samples are:
//
//   ρ² · p(1 − p) = ρ²/4
//   σ = ρ / (2√N)
//
// The sampler stratifies its samples, which only lowers the variance. So
// σ bounds it. The tolerance is 4σ. A correct render exceeds it in a pixel
// with probability below 10⁻⁴. At N = 1024, σ = ρ/64.
//
// Away from the edge, every sample agrees. Some columns' filters lie wholly
// on the plane, from column 5 on. Column 5's samples come no closer than
// 0.25 pixels to the edge. Those columns are ρ at 2.5 m. The columns wholly
// off the plane, up to column 3, are black. The middle column's depth is
// infinite, as some of its samples miss.
TEST(SessionTest, EdgeThroughPixelCentersCoversHalfOfEachPixel) {
  constexpr int kSamples = 1024;
  const auto render =
      Rendered(StageText(Projection::kOrthographic, 0.0, kSamples));
  ASSERT_NE(render, nullptr);
  const std::vector<float> albedo = PixelsOf(*render, "albedo");
  const std::vector<float> depth = PixelsOf(*render, "depth");
  ASSERT_EQ(depth.size(), kResolution * kResolution);
  const float sigma =
      kAlbedo / (2.0F * std::sqrt(static_cast<float>(kSamples)));
  for (std::size_t row = 0; row < kResolution; ++row) {
    for (std::size_t column = 0; column < kResolution; ++column) {
      const float red = albedo.at(IndexOf(column, row, kNormalChannels));
      const float distance = depth.at(IndexOf(column, row, 1));
      if (column < kMiddle) {
        EXPECT_EQ(red, 0.0F) << column << ", " << row;
        EXPECT_EQ(distance, std::numeric_limits<float>::infinity());
      } else if (column == kMiddle) {
        EXPECT_NEAR(red, kAlbedo / 2.0F, 4.0F * sigma) << row;
        EXPECT_EQ(distance, std::numeric_limits<float>::infinity());
      } else {
        EXPECT_NEAR(red, kAlbedo, 1e-5F) << column << ", " << row;
        EXPECT_NEAR(distance, kDistance, kDistance * 1e-5F);
      }
    }
  }
}

// A pinhole camera's depth is the distance along the ray. So depth grows
// toward the image's corners. A plane fills the camera's view, at distance
// d along the axis. A ray leaves the lens at an angle θ to the axis. It
// meets the plane after this distance along the ray:
//
//   d / cos θ = d · √(1 + tan²θ)
//
// A sample at screen offset (s_x, s_y) from the axis, on the plane z = -1
// (include/umbra/render/backend/camera/camera_rays.h), has this angle:
//
//   tan²θ = s_x² + s_y²
//
// A pixel spans a / (F · R) of the screen. Here a is the aperture, F the
// focal length and R the resolution. A pixel's samples lie within 0.75
// pixels of its center along each axis. So the pixel's depth, their mean,
// lies between d · √(1 + tan²θ) at the nearest and the farthest points of
// that square. For the middle pixel, the nearest point is the axis itself,
// at d.
TEST(SessionTest, PinholeDepthIsTheDistanceAlongTheRay) {
  const auto render =
      Rendered(StageText(Projection::kPerspective, -1000.0, 16));
  ASSERT_NE(render, nullptr);
  const std::vector<float> depth = PixelsOf(*render, "depth");
  ASSERT_EQ(depth.size(), kResolution * kResolution);
  const double pixel = kAperture / (kFocalLength * kResolution);
  constexpr double kReach = 0.75;
  // The depth at a screen offset of `across` and `down` pixels from the
  // axis.
  const auto along = [pixel](double across, double down) {
    return static_cast<double>(kDistance) *
           std::sqrt(1.0 +
                     (pixel * pixel * ((across * across) + (down * down))));
  };
  // The middle pixel, on the axis.
  const auto middle =
      static_cast<double>(depth.at(IndexOf(kMiddle, kMiddle, 1)));
  EXPECT_GE(middle, along(0.0, 0.0) * (1.0 - 1e-5));
  EXPECT_LE(middle, along(kReach, kReach) * (1.0 + 1e-5));
  // A corner pixel, 4 pixels off the axis along each direction.
  const auto offset = static_cast<double>(kMiddle);
  const auto corner = static_cast<double>(depth.at(IndexOf(0, 0, 1)));
  EXPECT_GE(corner, along(offset - kReach, offset - kReach) * (1.0 - 1e-5));
  EXPECT_LE(corner, along(offset + kReach, offset + kReach) * (1.0 + 1e-5));
}

// The frames of a run over a still scene draw samples of their own. The
// frame's number in the run chooses the samples. The test renders frames 0
// and 1 at the same time code, of one sample each:
//
// 1. The depth of the pinhole's plane varies with where in its pixel a ray
//    leaves. So the two frames differ in every pixel off the axis. Only
//    the number tells them apart.
// 2. A second session renders frame 1 alone, as a render node that joins
//    there does, or a resumed run. It draws the same samples as the
//    session that rendered frame 0 first.
TEST(SessionTest, FramesOfARunDrawOtherSamplesOfAStillScene) {
  const std::string stage = StageText(Projection::kPerspective, -1000.0, 1);
  auto run = StageRender::Open(stage);
  ASSERT_TRUE(run.has_value()) << run.error().message();
  ASSERT_TRUE(
      (*run)->RenderFrame(base::quantity::TimeCode(1.0), 0).has_value());
  const std::vector<float> first = PixelsOf(**run, "depth");
  ASSERT_TRUE(
      (*run)->RenderFrame(base::quantity::TimeCode(1.0), 1).has_value());
  const std::vector<float> second = PixelsOf(**run, "depth");
  auto joined = StageRender::Open(stage);
  ASSERT_TRUE(joined.has_value()) << joined.error().message();
  ASSERT_TRUE(
      (*joined)->RenderFrame(base::quantity::TimeCode(1.0), 1).has_value());
  const std::vector<float> alone = PixelsOf(**joined, "depth");

  ASSERT_EQ(first.size(), kResolution * kResolution);
  ASSERT_EQ(second.size(), first.size());
  ASSERT_EQ(alone.size(), first.size());
  for (std::size_t pixel = 0; pixel < first.size(); ++pixel) {
    if (pixel != IndexOf(kMiddle, kMiddle, 1)) {
      EXPECT_NE(first.at(pixel), second.at(pixel)) << "pixel " << pixel;
    }
    EXPECT_FLOAT_EQ(alone.at(pixel), second.at(pixel)) << "pixel " << pixel;
  }
}

// The stage that the edits change. An orthographic camera at the origin
// looks down -Z over 20 × 20 units. It renders the color, albedo, normal
// and depth vars, at 16 × 16 pixels and 16 samples per pixel. In front of
// the camera, from the nearest:
//
// - a green rect light 4 units wide, centered at (5, 5, -200);
// - a red square 6 units wide, from (-7, -7) to (-1, -1), at z = -250;
// - a gray backdrop at z = -500 that fills the view.
//
// The light and the square each carry a translation for an edit to change.
// The square's translation is 0.
constexpr std::string_view kEditedStage = R"(#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 0.01
    upAxis = "Y"
    renderSettingsPrimPath = "/Render/settings"
)

def Xform "World"
{
    def Camera "camera"
    {
        token projection = "orthographic"
        float focalLength = 50
        float horizontalAperture = 200
        float verticalAperture = 200
        float2 clippingRange = (1, 100000)
    }

    def Material "red"
    {
        token outputs:surface.connect = </World/red/surface.outputs:surface>
        def Shader "surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor = (0.8, 0.2, 0.1)
            token outputs:surface
        }
    }

    def Material "gray"
    {
        token outputs:surface.connect = </World/gray/surface.outputs:surface>
        def Shader "surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor = (0.5, 0.5, 0.5)
            token outputs:surface
        }
    }

    def RectLight "lamp"
    {
        float inputs:width = 4
        float inputs:height = 4
        color3f inputs:color = (0.2, 0.9, 0.3)
        double3 xformOp:translate = (5, 5, -200)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Mesh "square" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        rel material:binding = </World/red>
        uniform bool doubleSided = 1
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-7, -7, -250), (-1, -7, -250), (-1, -1, -250),
                            (-7, -1, -250)]
        double3 xformOp:translate = (0, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Mesh "backdrop" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        rel material:binding = </World/gray>
        uniform bool doubleSided = 1
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-20, -20, -500), (20, -20, -500), (20, 20, -500),
                            (-20, 20, -500)]
    }
}

def Scope "Render"
{
    def RenderSettings "settings"
    {
        rel camera = </World/camera>
        int2 resolution = (16, 16)
        int umbra:samplesPerPixel = 16
        rel products = </Render/product>
    }

    def RenderProduct "product"
    {
        token productName = "product.exr"
        rel orderedVars = [</Render/color>, </Render/albedo>,
                           </Render/normal>, </Render/depth>]
    }

    def RenderVar "color"
    {
        uniform string sourceName = "color"
    }
    def RenderVar "albedo"
    {
        uniform string sourceName = "albedo"
    }
    def RenderVar "normal"
    {
        uniform string sourceName = "normal"
    }
    def RenderVar "depth"
    {
        uniform string sourceName = "depth"
    }
}
)";

// The vars of kEditedStage that the tests compare an edit's frames on.
constexpr std::array<std::string_view, 4> kEditedVars = {
    "color",
    "albedo",
    "normal",
    "depth",
};

// An edit of a stage, which OpenUSD makes to the stage's root layer.
using Edit = void (*)(const pxr::UsdStageRefPtr& stage);

// Returns the text of the stage `usda` with `edit` made to it. The edit
// goes to a copy of the stage's layer in memory. The function then writes
// that copy out as text.
std::string EditedText(std::string_view usda, Edit edit) {
  const pxr::SdfLayerRefPtr layer = pxr::SdfLayer::CreateAnonymous(".usda");
  EXPECT_TRUE(layer->ImportFromString(std::string(usda)));
  edit(pxr::UsdStage::Open(layer));
  std::string text;
  EXPECT_TRUE(layer->ExportToString(&text));
  return text;
}

// Returns the pixels of each var of kEditedVars, in that order.
std::vector<std::vector<float>> ImageOf(const StageRender& render) {
  std::vector<std::vector<float>> image;
  for (const std::string_view var : kEditedVars) {
    image.push_back(PixelsOf(render, var));
  }
  return image;
}

// Whether two pixel values agree up to float rounding, relative to their
// size. A pixel's running mean takes in its sample passes in the order the
// device's threads finish them. That order varies from render to render.
// An infinite depth, where every sample misses, agrees only with itself.
bool AgreeUpToRounding(float a, float b) {
  if (std::isinf(a) || std::isinf(b)) {
    return a == b;
  }
  constexpr float kRounding = 1e-5F;
  return std::abs(a - b) <= kRounding * std::max(1.0F, std::abs(a));
}

// Expects that an edit between frames renders as the edited stage does
// from scratch. The function works in these steps:
//
// 1. Render kEditedStage at time code 1.
// 2. Make `edit` to the session's stage, and render time code 2. The
//    session syncs the edit through Hydra. It commits the edit to the
//    device as a change set. The device applies the change set to the
//    render data it already holds
//    (docs/adr/0013-devices-render-from-their-own-memory.md).
// 3. Render the edited stage at time code 2 from scratch, in a session of
//    its own. That session's device builds its render data whole.
// 4. Compare the two renders of time code 2.
//
// Both renders draw the same samples. A sample depends only on its pixel,
// its index and the frame's number in the run, which is 0 for both
// (include/umbra/render/backend/sampler/sampler.h). So the images agree up to
// rounding only if the device holds the edited scene, no more and no less. The
// edit must also show. The render at time code 1 differs from the fresh render
// somewhere. Otherwise the test would pass with the edit dropped.
void ExpectEditedFrameMatchesFreshRender(Edit edit) {
  auto edited = StageRender::Open(kEditedStage);
  ASSERT_TRUE(edited.has_value()) << edited.error().message();
  const auto first = (*edited)->RenderFrame(base::quantity::TimeCode(1.0));
  ASSERT_TRUE(first.has_value()) << first.error().message();
  const std::vector<std::vector<float>> before = ImageOf(**edited);
  // OpenUSD's layer registry hands back the layer that the session's stage
  // holds. A stage opened on that layer edits it, and the edit notifies the
  // session's stage.
  const pxr::SdfLayerRefPtr layer =
      pxr::SdfLayer::FindOrOpen((*edited)->scene().string());
  ASSERT_TRUE(layer);
  edit(pxr::UsdStage::Open(layer));
  const auto second = (*edited)->RenderFrame(base::quantity::TimeCode(2.0));
  ASSERT_TRUE(second.has_value()) << second.error().message();
  const std::vector<std::vector<float>> after = ImageOf(**edited);

  auto fresh = StageRender::Open(EditedText(kEditedStage, edit));
  ASSERT_TRUE(fresh.has_value()) << fresh.error().message();
  const auto frame = (*fresh)->RenderFrame(base::quantity::TimeCode(2.0));
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  const std::vector<std::vector<float>> expected = ImageOf(**fresh);

  bool shows = false;
  for (std::size_t var = 0; var < kEditedVars.size(); ++var) {
    const std::string_view name = kEditedVars.at(var);
    ASSERT_FALSE(expected.at(var).empty()) << name;
    ASSERT_EQ(after.at(var).size(), expected.at(var).size()) << name;
    ASSERT_EQ(before.at(var).size(), expected.at(var).size()) << name;
    for (std::size_t index = 0; index < expected.at(var).size(); ++index) {
      const float value = after.at(var).at(index);
      const float fresh_value = expected.at(var).at(index);
      EXPECT_TRUE(AgreeUpToRounding(value, fresh_value))
          << name << "[" << index << "]: " << value << " after the edit, "
          << fresh_value << " rendered from scratch";
      shows =
          shows || !AgreeUpToRounding(before.at(var).at(index), fresh_value);
    }
  }
  EXPECT_TRUE(shows) << "the edit does not change the image";
}

// A material's parameter edited between frames shows in the next frame.
// The square's red turns blue. The edit reaches the device as a change to
// the material network alone. The device resolves its base color again.
TEST(SessionTest, MaterialParameterEditedBetweenFramesShowsInTheNextFrame) {
  ExpectEditedFrameMatchesFreshRender([](const pxr::UsdStageRefPtr& stage) {
    stage
        ->GetAttributeAtPath(
            pxr::SdfPath("/World/red/surface.inputs:diffuseColor"))
        .Set(pxr::GfVec3f(0.1F, 0.3F, 0.9F));
  });
}

// A mesh's transform edited between frames shows in the next frame. The
// square moves 6 units right and 7 up, to span (-1, 0) to (5, 6). Part of
// it lies behind the light. The edit reaches the device as a new transform
// of the mesh's instance. The mesh's points stay as they are.
TEST(SessionTest, MeshTransformEditedBetweenFramesShowsInTheNextFrame) {
  ExpectEditedFrameMatchesFreshRender([](const pxr::UsdStageRefPtr& stage) {
    stage->GetAttributeAtPath(pxr::SdfPath("/World/square.xformOp:translate"))
        .Set(pxr::GfVec3d(6.0, 7.0, 0.0));
  });
}

// A light moved between frames shows in the next frame. The rect light
// goes from the top right of the view to the bottom right, at (4, -5, -200).
// Camera rays see a light's shape, in its color
// (include/umbra/render/backend/light/light_shapes.h). So the edit shows. It
// reaches the device as a new transform of the light. The device places the
// light's shape again in its acceleration structure.
TEST(SessionTest, LightMovedBetweenFramesShowsInTheNextFrame) {
  ExpectEditedFrameMatchesFreshRender([](const pxr::UsdStageRefPtr& stage) {
    stage->GetAttributeAtPath(pxr::SdfPath("/World/lamp.xformOp:translate"))
        .Set(pxr::GfVec3d(4.0, -5.0, -200.0));
  });
}

// A prim added and one removed between frames show in the next frame. The
// red square goes. A triangle with no material comes in the bottom right of
// the view, in the fallback material's gray. The edit reaches the device as
// a prototype removed, with its instance, and a new prototype and instance.
TEST(SessionTest, PrimAddedAndRemovedBetweenFramesShowInTheNextFrame) {
  ExpectEditedFrameMatchesFreshRender([](const pxr::UsdStageRefPtr& stage) {
    EXPECT_TRUE(stage->RemovePrim(pxr::SdfPath("/World/square")));
    const pxr::UsdPrim triangle = stage->DefinePrim(
        pxr::SdfPath("/World/triangle"), pxr::TfToken("Mesh"));
    triangle
        .CreateAttribute(pxr::TfToken("subdivisionScheme"),
                         pxr::SdfValueTypeNames->Token, /*custom=*/false,
                         pxr::SdfVariabilityUniform)
        .Set(pxr::TfToken("none"));
    triangle
        .CreateAttribute(pxr::TfToken("faceVertexCounts"),
                         pxr::SdfValueTypeNames->IntArray)
        .Set(pxr::VtIntArray{3});
    triangle
        .CreateAttribute(pxr::TfToken("faceVertexIndices"),
                         pxr::SdfValueTypeNames->IntArray)
        .Set(pxr::VtIntArray{0, 1, 2});
    triangle
        .CreateAttribute(pxr::TfToken("points"),
                         pxr::SdfValueTypeNames->Point3fArray)
        .Set(pxr::VtVec3fArray{
            pxr::GfVec3f(1.0F, -8.0F, -300.0F),
            pxr::GfVec3f(8.0F, -8.0F, -300.0F),
            pxr::GfVec3f(8.0F, -1.0F, -300.0F),
        });
  });
}

// The stage whose frames a session syncs in order or jumps to. It has
// kEditedStage's camera, settings and backdrop. Its prims are animated over
// frames 1 to 3. So each frame that a session syncs in order changes what
// the frame before left on the device:
//
// - The green rect light moves down the right of the view.
// - The red square moves from the bottom left to the top left.
// - A blue triangle is visible at frame 2 alone.
// - Two native instances of one red tile sit in the bottom right. OpenUSD
//   shares them through a prototype. The second is hidden from frame 3.
constexpr std::string_view kAnimatedStage = R"(#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 0.01
    upAxis = "Y"
    startTimeCode = 1
    endTimeCode = 3
    renderSettingsPrimPath = "/Render/settings"
)

def Xform "World"
{
    def Camera "camera"
    {
        token projection = "orthographic"
        float focalLength = 50
        float horizontalAperture = 200
        float verticalAperture = 200
        float2 clippingRange = (1, 100000)
    }

    def Material "red"
    {
        token outputs:surface.connect = </World/red/surface.outputs:surface>
        def Shader "surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor = (0.8, 0.2, 0.1)
            token outputs:surface
        }
    }

    def Material "blue"
    {
        token outputs:surface.connect = </World/blue/surface.outputs:surface>
        def Shader "surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor = (0.1, 0.3, 0.9)
            token outputs:surface
        }
    }

    def Material "gray"
    {
        token outputs:surface.connect = </World/gray/surface.outputs:surface>
        def Shader "surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            color3f inputs:diffuseColor = (0.5, 0.5, 0.5)
            token outputs:surface
        }
    }

    def RectLight "lamp"
    {
        float inputs:width = 4
        float inputs:height = 4
        color3f inputs:color = (0.2, 0.9, 0.3)
        double3 xformOp:translate.timeSamples = {
            1: (5, 5, -200),
            2: (5, 0, -200),
            3: (5, -5, -200),
        }
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Mesh "square" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        rel material:binding = </World/red>
        uniform bool doubleSided = 1
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-7, -7, -250), (-1, -7, -250), (-1, -1, -250),
                            (-7, -1, -250)]
        double3 xformOp:translate.timeSamples = {
            1: (0, 0, 0),
            2: (0, 4, 0),
            3: (0, 8, 0),
        }
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Mesh "triangle" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        rel material:binding = </World/blue>
        uniform bool doubleSided = 1
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [3]
        int[] faceVertexIndices = [0, 1, 2]
        point3f[] points = [(-2, -2, -300), (2, -2, -300), (0, 2, -300)]
        token visibility.timeSamples = {
            1: "invisible",
            2: "inherited",
            3: "invisible",
        }
    }

    def Xform "tiles"
    {
        def Xform "first" (
            instanceable = true
            prepend references = </Tile>
        )
        {
            double3 xformOp:translate = (2, -8, 0)
            uniform token[] xformOpOrder = ["xformOp:translate"]
        }

        def Xform "second" (
            instanceable = true
            prepend references = </Tile>
        )
        {
            double3 xformOp:translate = (5, -8, 0)
            uniform token[] xformOpOrder = ["xformOp:translate"]
            token visibility.timeSamples = {
                1: "inherited",
                3: "invisible",
            }
        }
    }

    def Mesh "backdrop" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        rel material:binding = </World/gray>
        uniform bool doubleSided = 1
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-20, -20, -500), (20, -20, -500), (20, 20, -500),
                            (-20, 20, -500)]
    }
}

class Xform "Tile"
{
    def Mesh "mesh" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        rel material:binding = </World/red>
        uniform bool doubleSided = 1
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(0, 0, -260), (2, 0, -260), (2, 2, -260),
                            (0, 2, -260)]
    }
}

def Scope "Render"
{
    def RenderSettings "settings"
    {
        rel camera = </World/camera>
        int2 resolution = (16, 16)
        int umbra:samplesPerPixel = 16
        rel products = </Render/product>
    }

    def RenderProduct "product"
    {
        token productName = "product.$F4.exr"
        rel orderedVars = [</Render/color>, </Render/albedo>,
                           </Render/normal>, </Render/depth>]
    }

    def RenderVar "color"
    {
        uniform string sourceName = "color"
    }
    def RenderVar "albedo"
    {
        uniform string sourceName = "albedo"
    }
    def RenderVar "normal"
    {
        uniform string sourceName = "normal"
    }
    def RenderVar "depth"
    {
        uniform string sourceName = "depth"
    }
}
)";

// A frame does not depend on the sync's history. One session syncs and
// renders frames 1, 2 and 3 of kAnimatedStage in order. A fresh session
// jumps straight to frame 3. Both renders of frame 3 agree.
//
// By frame 3, the session in order holds what the frames before left:
//
// - IDs that its ledger gave the triangle that came and went;
// - the hidden instance;
// - a BVH refit around moved prims.
//
// The fresh session builds all of it once. Nothing a sample computes may
// depend on that difference (Determinism in docs/architecture.md). A render
// node joins a distributed render at any frame. Its passes merge with those
// of render nodes that synced every frame before.
//
// The images agree up to rounding. A sample depends only on its pixel, its
// index and the frame's number in the run, which is 0 for all of them
// (include/umbra/render/backend/sampler/sampler.h). Only the order of the
// running means varies. Frame 1 must differ from frame 3. Otherwise the test
// would pass on a stage that does not move.
TEST(SessionTest, FrameSyncedInOrderMatchesFrameJumpedTo) {
  auto in_order = StageRender::Open(kAnimatedStage);
  ASSERT_TRUE(in_order.has_value()) << in_order.error().message();
  std::vector<std::vector<float>> first;
  for (const double frame : {1.0, 2.0, 3.0}) {
    const base::quantity::TimeCode time_code(frame);
    const auto rendered = (*in_order)->RenderFrame(time_code);
    ASSERT_TRUE(rendered.has_value()) << rendered.error().message();
    if (frame == 1.0) {
      first = ImageOf(**in_order);
    }
  }
  const std::vector<std::vector<float>> synced = ImageOf(**in_order);

  auto jumped = StageRender::Open(kAnimatedStage);
  ASSERT_TRUE(jumped.has_value()) << jumped.error().message();
  const auto rendered = (*jumped)->RenderFrame(base::quantity::TimeCode(3.0));
  ASSERT_TRUE(rendered.has_value()) << rendered.error().message();
  const std::vector<std::vector<float>> expected = ImageOf(**jumped);

  bool moves = false;
  for (std::size_t var = 0; var < kEditedVars.size(); ++var) {
    const std::string_view name = kEditedVars.at(var);
    ASSERT_FALSE(expected.at(var).empty()) << name;
    ASSERT_EQ(synced.at(var).size(), expected.at(var).size()) << name;
    ASSERT_EQ(first.at(var).size(), expected.at(var).size()) << name;
    for (std::size_t index = 0; index < expected.at(var).size(); ++index) {
      const float value = synced.at(var).at(index);
      const float jumped_value = expected.at(var).at(index);
      EXPECT_TRUE(AgreeUpToRounding(value, jumped_value))
          << name << "[" << index << "]: " << value << " synced in order, "
          << jumped_value << " jumped to";
      moves =
          moves || !AgreeUpToRounding(first.at(var).at(index), jumped_value);
    }
  }
  EXPECT_TRUE(moves) << "frame 1 and frame 3 are the same image";
}

// Returns the stage of StageText under the orthographic camera, at
// `samples` samples per pixel. The stage has no plane. `prims` join /World
// instead.
std::string OrthographicStageWith(std::string_view prims, int samples = 4) {
  std::string stage =
      StageText(Projection::kOrthographic, std::nullopt, samples);
  const std::string_view world_end = "\n}\n\ndef Scope \"Render\"";
  const std::size_t at = stage.find(world_end);
  EXPECT_NE(at, std::string::npos);
  stage.insert(at, prims);
  return stage;
}

// The width of a pixel in the orthographic view, in stage units. The view
// is 20 tenths of a unit wide, so 2 cm. Column `column` is centered here:
//
//   x = -1 + (column + 1/2) · 2/9 cm
//
// A row is centered at the same y, counted from the bottom.
constexpr double kPixelUnits = 2.0 / static_cast<double>(kResolution);

// A hole leaves its face out. A plane across the view at kDistanceUnits has
// two faces, the left one (x < 0) and the right one. The right face is
// authored as a hole. The columns whose filter lies wholly left of x = 0,
// up to column 3, show the plane. The columns wholly right of it, from
// column 5, show nothing.
TEST(SessionTest, AHoleLeavesItsFaceOut) {
  const auto render =
      Rendered(OrthographicStageWith(std::format(R"(
    def Mesh "plane" (prepend apiSchemas = ["MaterialBindingAPI"])
    {{
        rel material:binding = </World/gray>
        uniform bool doubleSided = 1
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4, 4]
        int[] faceVertexIndices = [0, 1, 2, 3, 1, 4, 5, 2]
        int[] holeIndices = [1]
        point3f[] points = [(-1000, -1000, -{0}), (0, -1000, -{0}),
                            (0, 1000, -{0}), (-1000, 1000, -{0}),
                            (1000, -1000, -{0}), (1000, 1000, -{0})]
    }})",
                                                 kDistanceUnits)));
  ASSERT_NE(render, nullptr);
  const std::vector<float> depth = PixelsOf(*render, "depth");
  ASSERT_EQ(depth.size(), kResolution * kResolution);
  for (std::size_t row = 0; row < kResolution; ++row) {
    for (std::size_t column = 0; column < kResolution; ++column) {
      const float value = depth.at(IndexOf(column, row, 1));
      if (column < kMiddle) {
        EXPECT_NEAR(value, kDistance, 1e-5F) << column << ", " << row;
      } else if (column > kMiddle) {
        EXPECT_EQ(value, std::numeric_limits<float>::infinity())
            << column << ", " << row;
      }
    }
  }
}

// Meshes of a broken topology are left out. A mesh whose topology cannot
// be triangulated has no surface. The stage holds three such meshes:
//
// - a face of two vertices;
// - face vertex counts that add up to more indices than there are;
// - an index past the points.
//
// The sync leaves each out. It warns once for them all, with the first
// mesh's path and reason. The render goes on with the rest of the stage,
// which here is nothing.
TEST(SessionTest, MeshesOfABrokenTopologyAreLeftOut) {
  auto render = StageRender::Open(OrthographicStageWith(R"(
    def Mesh "a_two_vertices"
    {
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [2]
        int[] faceVertexIndices = [0, 1]
        point3f[] points = [(-1000, 0, -250), (1000, 0, -250)]
    }
    def Mesh "b_counts"
    {
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2]
        point3f[] points = [(-1000, -1000, -250), (1000, -1000, -250),
                            (1000, 1000, -250)]
    }
    def Mesh "c_index"
    {
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [3]
        int[] faceVertexIndices = [0, 1, 7]
        point3f[] points = [(-1000, -1000, -250), (1000, -1000, -250),
                            (1000, 1000, -250)]
    })"));
  ASSERT_TRUE(render.has_value()) << render.error().message();
  const base::diagnostic::testing::LogCapture logged;
  const auto frame = (*render)->RenderFrame();
  const std::string lines = logged.Text();
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  EXPECT_TRUE(logged.TextAt(base::diagnostic::LogLevel::kWarning)
                  .contains("3 meshes are invalid, dropped"))
      << lines;
  for (const float value : PixelsOf(**render, "depth")) {
    EXPECT_EQ(value, std::numeric_limits<float>::infinity());
  }
}

// A point instancer places each copy at its own distance. It holds two
// copies of a tile 0.6 cm wide, both on the middle row. One lies 250 cm in
// front of the camera, through column 1. The other lies 300 cm away,
// through column 7. The middle of the view, between them, shows nothing.
TEST(SessionTest, APointInstancerPlacesEachCopy) {
  const double left = -1.0 + (1.5 * kPixelUnits);
  const double right = -1.0 + (7.5 * kPixelUnits);
  const auto render = Rendered(OrthographicStageWith(std::format(R"(
    def PointInstancer "copies"
    {{
        rel prototypes = [</World/copies/tile>]
        int[] protoIndices = [0, 0]
        point3f[] positions = [({0}, 0, -250), ({1}, 0, -300)]

        def Mesh "tile" (prepend apiSchemas = ["MaterialBindingAPI"])
        {{
            rel material:binding = </World/gray>
            uniform bool doubleSided = 1
            uniform token subdivisionScheme = "none"
            int[] faceVertexCounts = [4]
            int[] faceVertexIndices = [0, 1, 2, 3]
            point3f[] points = [(-0.3, -0.3, 0), (0.3, -0.3, 0),
                                (0.3, 0.3, 0), (-0.3, 0.3, 0)]
        }}
    }})",
                                                                 left, right)));
  ASSERT_NE(render, nullptr);
  const std::vector<float> depth = PixelsOf(*render, "depth");
  ASSERT_EQ(depth.size(), kResolution * kResolution);
  EXPECT_NEAR(depth.at(IndexOf(1, kMiddle, 1)), 2.5F, 1e-5F);
  EXPECT_NEAR(depth.at(IndexOf(7, kMiddle, 1)), 3.0F, 1e-5F);
  EXPECT_EQ(depth.at(IndexOf(kMiddle, kMiddle, 1)),
            std::numeric_limits<float>::infinity());
}

// An IES profile of type C, with one horizontal angle. Its candelas fall
// from 100 straight down to 50 sideways.
constexpr std::string_view kIesProfile = R"(IESNA:LM-63-2002
[TEST] umbra
TILT=NONE
1 1000 1 3 1 1 2 0 0 0
1 1 100
0 45 90
0
100 80 50
)";

// The prims of every kind a stage may hold. This render does not show
// them, but syncs and commits them:
//
// - a light of each shape, one shaped by an IES profile, and a dome guided
//   by a portal;
// - a mesh light;
// - a material of MaterialX, and one whose inputs are of every type a
//   parameter takes;
// - a subdivision surface, diced;
// - a mesh of no material, shaded by its displayColor;
// - a mesh whose faces are bound to two materials by subsets;
// - a mesh whose texture coordinates are indexed per corner;
// - a plane across the view.
constexpr std::string_view kEveryKindOfPrim = R"(
    def SphereLight "bulb" (prepend apiSchemas = ["ShapingAPI"])
    {
        float inputs:radius = 5
        asset inputs:shaping:ies:file = @./lamp.ies@
        double3 xformOp:translate = (0, 500, -250)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
    def DiskLight "disk"
    {
        float inputs:radius = 5
        float inputs:intensity = 2
        float inputs:exposure = 1
        bool inputs:normalize = 1
    }
    def CylinderLight "tube"
    {
        float inputs:length = 10
        float inputs:radius = 1
        bool inputs:enableColorTemperature = 1
        float inputs:colorTemperature = 3200
    }
    def DistantLight "sun"
    {
        float inputs:angle = 0.53
        color3f inputs:color = (1, 0.9, 0.8)
    }
    def RectLight "panel"
    {
        float inputs:width = 10
        float inputs:height = 10
    }
    def DomeLight "sky"
    {
        rel portals = </World/window>
    }
    def PortalLight "window"
    {
        float inputs:width = 10
        float inputs:height = 10
    }
    def Mesh "glow" (prepend apiSchemas = ["MeshLightAPI"])
    {
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [3]
        int[] faceVertexIndices = [0, 1, 2]
        point3f[] points = [(500, 0, -250), (510, 0, -250), (500, 10, -250)]
        float inputs:intensity = 5
    }
    def Material "standard"
    {
        token outputs:mtlx:surface.connect = </World/standard/surface.outputs:out>
        def Shader "surface"
        {
            uniform token info:id = "ND_standard_surface_surfaceshader"
            color3f inputs:base_color = (0.8, 0.2, 0.1)
            float inputs:specular_roughness = 0.4
            token outputs:out
        }
    }
    def Mesh "cube" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        rel material:binding = </World/standard>
        uniform token subdivisionScheme = "catmullClark"
        int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
        int[] faceVertexIndices = [0, 1, 3, 2, 2, 3, 5, 4, 4, 5, 7, 6,
                                   6, 7, 1, 0, 1, 7, 5, 3, 6, 0, 2, 4]
        point3f[] points = [(-5, -5, 5), (5, -5, 5), (-5, 5, 5), (5, 5, 5),
                            (-5, 5, -5), (5, 5, -5), (-5, -5, -5), (5, -5, -5)]
        double3 xformOp:translate = (500, 500, -250)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
    def Mesh "tinted"
    {
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [3]
        int[] faceVertexIndices = [0, 1, 2]
        point3f[] points = [(600, 0, -250), (610, 0, -250), (600, 10, -250)]
        color3f[] primvars:displayColor = [(0.05, 0.2, 0.6)] (
            interpolation = "constant"
        )
    }
    def Material "params"
    {
        token outputs:mtlx:surface.connect = </World/params/surface.outputs:out>
        def Shader "surface"
        {
            uniform token info:id = "ND_standard_surface_surfaceshader"
            float inputs:base = 0.5
            double inputs:metalness = 0.25
            bool inputs:thin_walled = 1
            vector3f inputs:normal = (0, 0, 1)
            float2 inputs:uv = (0.5, 0.5)
            color4f inputs:tint = (1, 0.5, 0.25, 1)
            int inputs:priority = 2
            string inputs:label = "test"
            float[] inputs:weights = [0.25, 0.75]
            int[] inputs:levels = [1, 2]
            string[] inputs:names = ["a", "b"]
            matrix4d inputs:frame = ((1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 1, 0), (0, 0, 0, 1))
            token outputs:out
        }
    }
    def Mesh "split" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        rel material:binding = </World/gray>
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [3, 3]
        int[] faceVertexIndices = [0, 1, 2, 0, 2, 3]
        point3f[] points = [(700, 0, -250), (710, 0, -250), (710, 10, -250),
                            (700, 10, -250)]
        uniform token subsetFamily:materialBind:familyType = "partition"
        def GeomSubset "first" (prepend apiSchemas = ["MaterialBindingAPI"])
        {
            uniform token elementType = "face"
            uniform token familyName = "materialBind"
            int[] indices = [0]
            rel material:binding = </World/standard>
        }
        def GeomSubset "second" (prepend apiSchemas = ["MaterialBindingAPI"])
        {
            uniform token elementType = "face"
            uniform token familyName = "materialBind"
            int[] indices = [1]
            rel material:binding = </World/params>
        }
    }
    def Mesh "plane" (prepend apiSchemas = ["MaterialBindingAPI"])
    {
        rel material:binding = </World/gray>
        uniform bool doubleSided = 1
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-1000, -1000, -250), (1000, -1000, -250),
                            (1000, 1000, -250), (-1000, 1000, -250)]
        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (
            interpolation = "faceVarying"
        )
        int[] primvars:st:indices = [0, 1, 2, 3]
        float[] primvars:weight = [0.5] (interpolation = "constant")
        normal3f[] normals = [(0, 0, 1), (0, 0, 1), (0, 0, 1), (0, 0, 1)] (
            interpolation = "vertex"
        )
    })";

// The debug lines of the USD component break down the load, the sync and
// the commit. The test renders a stage that holds every kind of prim, with
// those debug lines on. The lines are those that
// docs/adr/0023-phases-are-timed-and-reported.md fixes:
//
// - the prims of each type that synced;
// - the dicing;
// - the host copies;
// - what the commit added, its lights counted by shape and its materials
//   by kind, and the mesh of no material on its displayColor.
//
// Every prim of the stage is valid, its IES profile, subsets and indexed
// texture coordinates among them. So the only warnings are the two about
// the lights that the devices do not sample as authored. The plane across
// the view still shows its albedo. The rest lies out of view.
TEST(SessionTest, DebugLinesBreakDownTheLoadTheSyncAndTheCommit) {
  auto render = StageRender::Open(OrthographicStageWith(kEveryKindOfPrim));
  ASSERT_TRUE(render.has_value()) << render.error().message();
  {
    std::ofstream ies((*render)->directory() / "lamp.ies");
    ies << kIesProfile;
  }
  base::diagnostic::LogFilter filter;
  filter.SetThreshold(base::diagnostic::LogComponent::kUsd,
                      base::diagnostic::LogLevel::kDebug);
  std::optional<base::diagnostic::testing::LogCapture> logged(std::in_place,
                                                              filter);
  const auto frame = (*render)->RenderFrame();
  const std::string lines = logged->Text();
  const std::size_t warnings =
      logged->CountAt(base::diagnostic::LogLevel::kWarning);
  logged.reset();
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  // The devices sample no mesh light, and spread an IES profile evenly. The
  // log warns of this for the mesh light and the lamp.
  for (const std::string_view expected : {
           "1 mesh light lights no surface",
           "1 light spreads the mean of its IES profile",
       }) {
    EXPECT_TRUE(lines.contains(expected)) << expected << " in:\n" << lines;
  }
  EXPECT_EQ(warnings, 2U) << lines;
  for (const std::string_view expected : {
           "sync: ",
           "meshes",
           "materials",
           "lights",
           "dicing: ",
           "host copies: ",
           "committed: ",
           "sphere",
           "dome",
           "portal",
           "MaterialX",
           "1 mesh on displayColor",
       }) {
    EXPECT_TRUE(lines.contains(expected)) << expected << " in:\n" << lines;
  }
  const std::vector<float> albedo = PixelsOf(**render, "albedo");
  ASSERT_EQ(albedo.size(), kResolution * kResolution * kNormalChannels);
  EXPECT_NEAR(albedo.at(IndexOf(kMiddle, kMiddle, kNormalChannels)), kAlbedo,
              1e-5F);
}

// Motion blur averages an edge over the shutter. A plane's edge sweeps the
// whole view during the shutter. At frame 1, the shutter is open from
// frame 0.5 to 1.5. The edge moves from x = -1 cm, where the plane fills
// the view, to x = 1 cm, where the plane leaves it.
//
// The plane lies right of its edge. So the edge covers the pixel centered
// at x once the edge has passed it. That lasts for this part of the
// shutter, and the pixel's albedo is ρ times it:
//
//   (1 + x) / 2
//
// The albedo is ρ/2 in the middle column, less to the left and more to the
// right. At 256 samples per pixel, σ ≤ ρ/32, and the tolerance is 4σ.
TEST(SessionTest, MotionBlurAveragesAnEdgeOverTheShutter) {
  std::string stage = OrthographicStageWith(std::format(R"(
    def Mesh "plane" (prepend apiSchemas = ["MaterialBindingAPI"])
    {{
        rel material:binding = </World/gray>
        uniform bool doubleSided = 1
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(0, -1000, -{0}), (1000, -1000, -{0}),
                            (1000, 1000, -{0}), (0, 1000, -{0})]
        double3 xformOp:translate.timeSamples = {{
            0.5: (-1, 0, 0),
            1.5: (1, 0, 0),
        }}
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }}
    def Mesh "breathing"
    {{
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [3]
        int[] faceVertexIndices = [0, 1, 2]
        point3f[] points.timeSamples = {{
            0.5: [(800, 0, -250), (810, 0, -250), (800, 10, -250)],
            1.5: [(800, 0, -250), (820, 0, -250), (800, 20, -250)],
        }}
    }})",
                                                        kDistanceUnits),
                                            256);
  const std::string_view camera = "token projection = \"orthographic\"";
  const std::size_t at = stage.find(camera);
  ASSERT_NE(at, std::string::npos);
  stage.insert(at,
               "double shutter:open = -0.5\n        double shutter:close = "
               "0.5\n        ");
  auto render = StageRender::Open(stage);
  ASSERT_TRUE(render.has_value()) << render.error().message();
  const auto frame = (*render)->RenderFrame(base::quantity::TimeCode(1.0));
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  const std::vector<float> albedo = PixelsOf(**render, "albedo");
  ASSERT_EQ(albedo.size(), kResolution * kResolution * kNormalChannels);
  constexpr float kTolerance = 4.0F * kAlbedo / 32.0F;
  for (std::size_t column = 0; column < kResolution; ++column) {
    const double x = -1.0 + ((static_cast<double>(column) + 0.5) * kPixelUnits);
    const auto expected =
        static_cast<float>(static_cast<double>(kAlbedo) * (1.0 + x) / 2.0);
    EXPECT_NEAR(albedo.at(IndexOf(column, kMiddle, kNormalChannels)), expected,
                kTolerance)
        << "column " << column;
  }
}

// A light shaped by a broken IES profile warns, and still renders. The
// light's profile file is no IES profile. The sync warns, naming the file.
// The render goes on without the profile.
TEST(SessionTest, ALightOfABrokenIesProfileWarnsAndRenders) {
  auto render = StageRender::Open(OrthographicStageWith(R"(
    def SphereLight "bulb" (prepend apiSchemas = ["ShapingAPI"])
    {
        float inputs:radius = 5
        asset inputs:shaping:ies:file = @./broken.ies@
    })"));
  ASSERT_TRUE(render.has_value()) << render.error().message();
  {
    std::ofstream ies((*render)->directory() / "broken.ies");
    ies << "not a photometric file\n";
  }
  const base::diagnostic::testing::LogCapture logged;
  const auto frame = (*render)->RenderFrame();
  const std::string lines = logged.Text();
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  EXPECT_TRUE(logged.TextAt(base::diagnostic::LogLevel::kWarning)
                  .contains("broken.ies"))
      << lines;
}

// A moving copy of a point instancer blurs. The copy moves across the
// middle column during the shutter. So the copy covers the middle pixel for
// only part of the shutter. The pixel's albedo lies strictly between black
// and ρ.
TEST(SessionTest, AMovingCopyOfAnInstancerBlurs) {
  std::string stage = OrthographicStageWith(R"(
    def PointInstancer "copies"
    {
        rel prototypes = [</World/copies/tile>]
        int[] protoIndices = [0]
        point3f[] positions.timeSamples = {
            0.5: [(-1, 0, -250)],
            1.5: [(1, 0, -250)],
        }

        def Mesh "tile" (prepend apiSchemas = ["MaterialBindingAPI"])
        {
            rel material:binding = </World/gray>
            uniform bool doubleSided = 1
            uniform token subdivisionScheme = "none"
            int[] faceVertexCounts = [4]
            int[] faceVertexIndices = [0, 1, 2, 3]
            point3f[] points = [(-0.3, -0.3, 0), (0.3, -0.3, 0),
                                (0.3, 0.3, 0), (-0.3, 0.3, 0)]
        }
    })",
                                            64);
  const std::string_view camera = "token projection = \"orthographic\"";
  const std::size_t at = stage.find(camera);
  ASSERT_NE(at, std::string::npos);
  stage.insert(at,
               "double shutter:open = -0.5\n        double shutter:close = "
               "0.5\n        ");
  auto render = StageRender::Open(stage);
  ASSERT_TRUE(render.has_value()) << render.error().message();
  const auto frame = (*render)->RenderFrame(base::quantity::TimeCode(1.0));
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  const std::vector<float> albedo = PixelsOf(**render, "albedo");
  ASSERT_EQ(albedo.size(), kResolution * kResolution * kNormalChannels);
  const float middle = albedo.at(IndexOf(kMiddle, kMiddle, kNormalChannels));
  EXPECT_GT(middle, 0.1F * kAlbedo);
  EXPECT_LT(middle, 0.9F * kAlbedo);
}

// A var that umbra does not render is left out, with a warning. The
// product lists a motion vector var. The warning names it, and the other
// vars render as they do without it.
TEST(SessionTest, AVarNotRenderedIsLeftOutWithAWarning) {
  std::string stage = OrthographicStageWith("");
  const std::string_view vars = "</Render/normal>, </Render/depth>]";
  const std::size_t listed = stage.find(vars);
  ASSERT_NE(listed, std::string::npos);
  stage.replace(listed, vars.size(),
                "</Render/normal>, </Render/depth>, </Render/motion>]");
  const std::string_view depth = "uniform string sourceName = \"depth\"\n    }";
  const std::size_t defined = stage.find(depth);
  ASSERT_NE(defined, std::string::npos);
  stage.insert(defined + depth.size(), R"(
    def RenderVar "motion"
    {
        uniform string sourceName = "motionVector"
    })");
  auto render = StageRender::Open(stage);
  ASSERT_TRUE(render.has_value()) << render.error().message();
  const base::diagnostic::testing::LogCapture logged;
  const auto frame = (*render)->RenderFrame();
  const std::string lines = logged.Text();
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  EXPECT_TRUE(lines.contains("1 render var not supported")) << lines;
  EXPECT_TRUE(lines.contains("motionVector")) << lines;
  EXPECT_TRUE((*render)->Pixels("motion").empty());
  EXPECT_EQ((*render)->Pixels("depth").size(), kResolution * kResolution);
}

// A dome light whose texture does not resolve warns, and still lights the
// stage. The sync warns that the texture does not resolve. The render goes
// on.
TEST(SessionTest, ADomeOfATextureThatDoesNotResolveWarnsAndRenders) {
  auto render = StageRender::Open(OrthographicStageWith(R"(
    def DomeLight "sky"
    {
        asset inputs:texture:file = @./missing.exr@
        token inputs:texture:format = "latlong"
    })"));
  ASSERT_TRUE(render.has_value()) << render.error().message();
  const base::diagnostic::testing::LogCapture logged;
  const auto frame = (*render)->RenderFrame();
  const std::string lines = logged.Text();
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  EXPECT_TRUE(lines.contains("missing.exr does not resolve")) << lines;
}

// Throws from inside OpenUSD whenever a stage's contents change. A stage's
// contents change when it loads a prim. The throw is what a failure deep in
// OpenUSD looks like to the code that called it.
class ThrowingListener : public pxr::TfWeakBase {
 public:
  // Starts listening to every stage.
  ThrowingListener() {
    key_ = pxr::TfNotice::Register(pxr::TfCreateWeakPtr(this),
                                   &ThrowingListener::Throw);
  }
  ThrowingListener(const ThrowingListener&) = delete;
  ThrowingListener& operator=(const ThrowingListener&) = delete;
  ThrowingListener(ThrowingListener&&) = delete;
  ThrowingListener& operator=(ThrowingListener&&) = delete;
  ~ThrowingListener() { pxr::TfNotice::Revoke(key_); }

 private:
  // Throws, whatever the notice.
  void Throw(const pxr::UsdNotice::StageContentsChanged& /*notice*/) {
    throw std::runtime_error("listener failed");
  }

  // The registration that Revoke ends.
  pxr::TfNotice::Key key_;
};

// An exception inside OpenUSD, while the render plan is read, comes back
// as an error. The exception happens as OpenUSD loads the settings' prim.
// The delegate catches it at its edge. The error carries the exception's
// message. So the caller, built without exceptions, reports the error
// instead of terminating.
TEST(SessionTest, AnExceptionInsideOpenUsdReadingThePlanIsAnError) {
  auto render = StageRender::Open(OrthographicStageWith(""));
  ASSERT_TRUE(render.has_value()) << render.error().message();
  const ThrowingListener listener;
  const auto plan =
      ReadRenderPlan((*render)->scene().string(), "/Render/settings");
  ASSERT_FALSE(plan.has_value());
  EXPECT_EQ(plan.error().code(), base::core::ErrorCode::kInternal);
  EXPECT_TRUE(plan.error().message().contains("listener failed"))
      << plan.error().message();
}

// FindRenderSettings finds the settings by their prim's name. Without a
// name, it takes the stage's renderSettingsPrimPath.
TEST(SessionTest, TheSettingsAreFoundByTheirName) {
  auto render = StageRender::Open(OrthographicStageWith(""));
  ASSERT_TRUE(render.has_value()) << render.error().message();
  const std::string scene = (*render)->scene().string();
  for (const std::string_view name : {"settings", ""}) {
    const auto found = FindRenderSettings(scene, name);
    ASSERT_TRUE(found.has_value()) << found.error().message();
    ASSERT_TRUE(found->has_value()) << found->error().message();
    EXPECT_EQ(**found, "/Render/settings") << name;
  }
}

// A name that no RenderSettings prim has is the user's error, the inner
// one. The stage itself is read.
TEST(SessionTest, ANameThatNoSettingsHaveIsTheInnerError) {
  auto render = StageRender::Open(OrthographicStageWith(""));
  ASSERT_TRUE(render.has_value()) << render.error().message();
  const auto found = FindRenderSettings((*render)->scene().string(), "draft");
  ASSERT_TRUE(found.has_value()) << found.error().message();
  ASSERT_FALSE(found->has_value());
  EXPECT_EQ(found->error().code(), base::core::ErrorCode::kInvalidArgument);
  EXPECT_TRUE(found->error().message().contains("'draft'"))
      << found->error().message();
}

// A file that cannot be read is the outer error, whatever the name.
TEST(SessionTest, AFileThatCannotBeReadIsTheOuterError) {
  const std::filesystem::path missing =
      std::filesystem::path(::testing::TempDir()) / "missing.usda";
  const auto found = FindRenderSettings(missing.string(), "draft");
  ASSERT_FALSE(found.has_value());
  EXPECT_FALSE(found.error().message().empty());
}

}  // namespace
}  // namespace umbra::render::frontend::session
