// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a render end to end (include/umbra/delegate/session.h): a USD stage,
// written as text, opened in a Session on cpu0, synced through Hydra, committed
// to the device, its geometry, material and camera among it, and rendered by
// the render task, its every pass handed out at once and its film kept whole
// (tests/delegate/stage_render.h). Each test of one frame compares the buffers
// with a value derived from the scene alone, by geometry or by symmetry, never
// with an image a render once gave.
//
// The tests of an edit render a frame, edit the stage, and render the next:
// the session syncs only what the edit changed, and the device applies it,
// as a change set, to the render data it holds
// (docs/adr/0013-devices-render-from-their-own-memory.md). They compare that
// frame with a render of the edited stage from scratch, which builds the
// render data whole: the two must agree up to rounding, whatever the scene
// looks like, for each kind of edit (a light moved, a material's parameter
// changed, a mesh's transform changed, a prim added and one removed).
//
// What a pixel holds is the mean over its samples, each a camera ray traced to
// its first hit (include/umbra/device/film_layout.h):
//
// - the color var holds the direct light the ray carries, in CIE XYZ, black
//   where it meets nothing;
// - the albedo var holds the base color of what it meets;
// - the depth var holds the distance along the ray, in meters;
// - the normal var holds the geometric normal there, facing the ray.
//
// A pixel's samples are spread over it by the pixel filter, a Blackman-Harris
// window 1.5 pixels wide, so 0.75 pixels on each side of its center
// (include/umbra/film/pixel_filter.h).
//
// Other tests check what the sync makes of the stage: a face authored as a
// hole, and meshes of a broken topology, are left out; a point
// instancer places each copy at its own distance, and blurs a copy that
// moves; motion blur averages a moving edge over the shutter, by the part
// of it each pixel is covered; a light whose IES profile is broken, and a
// dome whose texture does not resolve, warn and render without them; a var
// umbra does not render is left out with a warning; and the debug lines of the
// USD component break down the load, the sync and the commit of a stage that
// holds every kind of prim, whose only warnings are of the lights that no
// device samples. One more checks the delegate's edge: an exception thrown
// inside OpenUSD while the render plan is read comes back as an error, not
// through the caller, which is built without exceptions.
//
// The stages are in centimeters (metersPerUnit = 0.01), so that every
// distance the buffers hold, in meters, checks the conversion from the
// stage's units too. Their camera sits at the origin and looks down -Z.
// The stages of one frame render 9 × 9 pixels: an odd resolution puts the
// center of the middle column, column 4, on the camera's axis.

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
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/render/render_product.h"
#include "umbra/spectrum/uplift.h"

namespace umbra::delegate {
namespace {

namespace pxr = PXR_NS;

// The pixels across and down.
constexpr std::size_t kResolution = 9;
// The column whose center lies on the camera's axis.
constexpr std::size_t kMiddle = kResolution / 2;
// How far the plane lies in front of the camera, in the stage's
// centimeters, and so in meters.
constexpr double kDistanceUnits = 250.0;
constexpr float kDistance = 2.5F;
// The plane's diffuseColor, a neutral gray: ρ in every channel.
constexpr float kAlbedo = 0.5F;
// The floats a color var's pixel takes: RGBA.
constexpr std::size_t kColorChannels = 4;
// The floats a normal var's pixel takes.
constexpr std::size_t kNormalChannels = 3;
// The pinhole camera's focal length and square aperture, in tenths of a
// stage unit as UsdGeomCamera authors them: their ratio alone matters.
constexpr double kFocalLength = 50.0;
constexpr double kAperture = 20.0;

// What the camera projects with.
enum class Projection : std::uint8_t {
  // Rays parallel to its axis.
  kOrthographic,
  // Rays through the center of its lens: a pinhole.
  kPerspective,
};

// A stage of one camera, of `projection`, and a gray plane across its view
// at kDistanceUnits, facing it, which spans x from `plane_left` to 1000
// units and y from -1000 to 1000; with no plane for no `plane_left`.
// `light`, the text of a light's prim, joins the world. The settings render the
// color, albedo, normal and depth vars at `samples` samples per pixel.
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

// The stage rendered once, at the default time; fails the test, and gives
// null, when it does not open or render.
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

// A copy of the pixels of the var named `var` of the render's first
// product, to read with bounds checked.
std::vector<float> PixelsOf(const StageRender& render, std::string_view var) {
  const std::span<const float> pixels = render.Pixels(var);
  return {pixels.begin(), pixels.end()};
}

// The index of the pixel at `column` and `row` in a buffer of `channels`
// floats per pixel: the pixels row by row from the top left.
std::size_t IndexOf(std::size_t column, std::size_t row, std::size_t channels) {
  return ((row * kResolution) + column) * channels;
}

// A plane that fills an orthographic view: every ray meets it, at the same
// distance and with the same normal, so every sample of every pixel is the
// same, but for the wavelengths it sees the color at, and every pixel holds
// the plane's values exactly, up to rounding. Each is the scene's:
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

// A rect light 1 m by 0.6 m, 1 m in front of the plane, beside the view. Its
// intensity is 2 nits and its exposure 1 stop, so its luminance is L = 4 nits.
// It spans 0.3 to 1.3 m along X and -0.3 to 0.3 m along Y. So its form factor,
// from the point the camera looks at, is twice the difference of two rects that
// have a corner on the light's axis (tests/integrator/form_factors.h). The
// plane must have the luminance ρ L F. This checks what the sync makes of a
// light: its units, its terms, its place and the side it emits from.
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

  using integrator::testing::FactorOfRectCorner;
  const double factor =
      2.0 * (FactorOfRectCorner(1.3, 0.3) - FactorOfRectCorner(0.3, 0.3));
  const double noise =
      integrator::testing::NoiseOf({.rgb = {1.0F, 1.0F, 1.0F}},
                                   spectrum::SpectralKind::kIlluminant)
          .deviations.at(1);
  // One sample is at most A / (π d²), for an area of 0.6 m² at 1 m or more.
  EXPECT_NEAR(luminance / (4.0 * static_cast<double>(kAlbedo)), factor,
              integrator::testing::FactorTolerance(
                  factor, {
                              .largest = 0.6 / std::numbers::pi,
                              .spectral_deviation = noise,
                              .count = static_cast<double>(kSamples * kPixels),
                          }));
}

// A stage that names no RenderSettings prim, opened with none given, is
// refused with the render's wording, which says how to name one.
TEST(SessionTest, AStageThatNamesNoSettingsIsRefused) {
  const auto opened = StageRender::Open("#usda 1.0\n");
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code(), core::ErrorCode::kInvalidArgument);
  EXPECT_EQ(opened.error().message(), render::kNoSettingsMessage);
}

// A view with nothing in it: every ray meets nothing, so every pixel is
// black, with an alpha of 1, and infinitely far.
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

// A plane whose edge runs down the camera's axis, x = 0, through the
// centers of the middle column's pixels, under an orthographic camera. The
// pixel filter is symmetric about a pixel's center, so a sample's offset
// falls on the plane's side with probability exactly 1/2: the middle
// column's albedo, the mean of the base colors its samples meet, is the Monte
// Carlo estimate of ρ/2.
//
// Each sample is ρ or 0, a Bernoulli variable of p = 1/2 scaled by ρ, of
// variance ρ²·p(1 − p) = ρ²/4; the mean of N independent samples has the
// standard deviation σ = ρ / (2√N). The sampler's samples are stratified,
// which only lowers the variance, so σ bounds it. The tolerance is 4σ, which
// a correct render exceeds in a pixel with probability below 10⁻⁴; at N =
// 1024, σ = ρ/64.
//
// Away from the edge every sample agrees: the columns whose filter lies
// wholly on the plane (from column 5, whose samples reach no closer than
// 0.25 pixels to the edge) are ρ at 2.5 m, and those wholly off it (up to
// column 3) are black. The middle column's depth is infinite, as some of
// its samples miss.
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

// A plane that fills a pinhole camera's view: a ray leaving the lens at an
// angle θ to the axis meets the plane at distance d away along the axis
// after d / cos θ = d·√(1 + tan²θ) along the ray, so depth grows toward
// the image's corners. A sample at screen offset (s_x, s_y) from the axis,
// on the plane z = -1 (include/umbra/camera/camera_rays.h), has tan²θ =
// s_x² + s_y². A pixel spans a / (F·R) of the screen, a the aperture, F the
// focal length and R the resolution, and its samples lie within 0.75
// pixels of its center along each axis, so its depth, their mean, lies
// between d·√(1 + tan²θ) at the nearest and the farthest points of that
// square. For the middle pixel, the nearest is the axis itself, d.
TEST(SessionTest, PinholeDepthIsTheDistanceAlongTheRay) {
  const auto render =
      Rendered(StageText(Projection::kPerspective, -1000.0, 16));
  ASSERT_NE(render, nullptr);
  const std::vector<float> depth = PixelsOf(*render, "depth");
  ASSERT_EQ(depth.size(), kResolution * kResolution);
  const double pixel = kAperture / (kFocalLength * kResolution);
  constexpr double kReach = 0.75;
  // The depth at a screen offset of `across` and `down` pixels from the axis.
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
  // A corner pixel, 4 pixels off the axis along each.
  const auto offset = static_cast<double>(kMiddle);
  const auto corner = static_cast<double>(depth.at(IndexOf(0, 0, 1)));
  EXPECT_GE(corner, along(offset - kReach, offset - kReach) * (1.0 - 1e-5));
  EXPECT_LE(corner, along(offset + kReach, offset + kReach) * (1.0 + 1e-5));
}

// The frames of a run over a scene that does not move each draw samples of
// their own, by the frame's number in the run: the depth of the pinhole's
// plane, which varies with where in its pixel a ray leaves, differs between
// two frames in every pixel off the axis, each of one sample, the same
// pass. The number alone tells them apart, as the time code is the same; and
// a session that renders frame 1 alone, as a render node that joins there or
// a resumed run does, draws its samples as the one that rendered frame 0
// before.
TEST(SessionTest, FramesOfARunDrawOtherSamplesOfAStillScene) {
  const std::string stage = StageText(Projection::kPerspective, -1000.0, 1);
  auto run = StageRender::Open(stage);
  ASSERT_TRUE(run.has_value()) << run.error().message();
  ASSERT_TRUE((*run)->RenderFrame(1.0, 0).has_value());
  const std::vector<float> first = PixelsOf(**run, "depth");
  ASSERT_TRUE((*run)->RenderFrame(1.0, 1).has_value());
  const std::vector<float> second = PixelsOf(**run, "depth");
  auto joined = StageRender::Open(stage);
  ASSERT_TRUE(joined.has_value()) << joined.error().message();
  ASSERT_TRUE((*joined)->RenderFrame(1.0, 1).has_value());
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

// The stage the edits change: an orthographic camera at the origin, looking
// down -Z over 20 × 20 units, renders the color, albedo, normal and depth
// vars at 16 × 16 pixels and 16 samples per pixel. Before it, from the
// nearest: a green rect light 4 units wide, centered at (5, 5, -200); a red
// square 6 units wide, from (-7, -7) to (-1, -1) at z = -250; and a gray
// backdrop at z = -500 that fills the view. The light and the square each
// carry a translation, the square's 0, for an edit to change.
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

// The vars of kEditedStage, which an edit's frames are compared on.
constexpr std::array<std::string_view, 4> kEditedVars = {
    "color",
    "albedo",
    "normal",
    "depth",
};

// An edit of a stage, made through OpenUSD to its root layer.
using Edit = void (*)(const pxr::UsdStageRefPtr& stage);

// The text of the stage `usda` with `edit` made to it: the edit is made to a
// copy of its layer, in memory, which is then written out.
std::string EditedText(std::string_view usda, Edit edit) {
  const pxr::SdfLayerRefPtr layer = pxr::SdfLayer::CreateAnonymous(".usda");
  EXPECT_TRUE(layer->ImportFromString(std::string(usda)));
  edit(pxr::UsdStage::Open(layer));
  std::string text;
  EXPECT_TRUE(layer->ExportToString(&text));
  return text;
}

// The pixels of each var of kEditedVars, in that order.
std::vector<std::vector<float>> ImageOf(const StageRender& render) {
  std::vector<std::vector<float>> image;
  for (const std::string_view var : kEditedVars) {
    image.push_back(PixelsOf(render, var));
  }
  return image;
}

// Whether two pixel values agree up to float rounding, relative to their
// size: a pixel's running mean takes in its sample passes in the order the
// device's threads finish them, which varies from render to render. An
// infinite depth, where every sample misses, agrees with itself alone.
bool AgreeUpToRounding(float a, float b) {
  if (std::isinf(a) || std::isinf(b)) {
    return a == b;
  }
  constexpr float kRounding = 1e-5F;
  return std::abs(a - b) <= kRounding * std::max(1.0F, std::abs(a));
}

// Renders kEditedStage at frame 1, makes `edit` to the session's stage and
// renders frame 2: the session syncs the edit through Hydra and commits it
// to the device as a change set, which the device applies to the render
// data it already holds
// (docs/adr/0013-devices-render-from-their-own-memory.md). Then renders the
// edited stage at frame 2 from scratch, in a session of its own, whose device
// builds its render data whole. Both frames 2 draw the same samples, since a
// sample depends on its pixel, its index and the frame's number in the run
// alone, 0 for both (include/umbra/sampling/sampler.h), so their images agree
// up to rounding only if the change set left the device holding the edited
// scene, no more and no less. The edit must show: frame 1, of the stage before
// it, differs from the fresh render somewhere, or the test would pass with the
// edit dropped.
void ExpectEditedFrameMatchesFreshRender(Edit edit) {
  auto edited = StageRender::Open(kEditedStage);
  ASSERT_TRUE(edited.has_value()) << edited.error().message();
  const auto first = (*edited)->RenderFrame(1.0);
  ASSERT_TRUE(first.has_value()) << first.error().message();
  const std::vector<std::vector<float>> before = ImageOf(**edited);
  // OpenUSD's layer registry hands back the layer the session's stage holds,
  // and a stage opened on it edits that layer, which notifies the session's.
  const pxr::SdfLayerRefPtr layer =
      pxr::SdfLayer::FindOrOpen((*edited)->scene().string());
  ASSERT_TRUE(layer);
  edit(pxr::UsdStage::Open(layer));
  const auto second = (*edited)->RenderFrame(2.0);
  ASSERT_TRUE(second.has_value()) << second.error().message();
  const std::vector<std::vector<float>> after = ImageOf(**edited);

  auto fresh = StageRender::Open(EditedText(kEditedStage, edit));
  ASSERT_TRUE(fresh.has_value()) << fresh.error().message();
  const auto frame = (*fresh)->RenderFrame(2.0);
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

// A material's parameter changed: the square's red turns blue. The edit
// reaches the device as a change to the material network alone, whose base
// color the device resolves again.
TEST(SessionTest, MaterialParameterEditedBetweenFramesShowsInTheNextFrame) {
  ExpectEditedFrameMatchesFreshRender([](const pxr::UsdStageRefPtr& stage) {
    stage
        ->GetAttributeAtPath(
            pxr::SdfPath("/World/red/surface.inputs:diffuseColor"))
        .Set(pxr::GfVec3f(0.1F, 0.3F, 0.9F));
  });
}

// A mesh's transform changed: the square moves 6 units right and 7 up, to
// span (-1, 0) to (5, 6), part of it behind the light. The edit reaches the
// device as a new transform of the mesh's instance, with its points as they
// were.
TEST(SessionTest, MeshTransformEditedBetweenFramesShowsInTheNextFrame) {
  ExpectEditedFrameMatchesFreshRender([](const pxr::UsdStageRefPtr& stage) {
    stage->GetAttributeAtPath(pxr::SdfPath("/World/square.xformOp:translate"))
        .Set(pxr::GfVec3d(6.0, 7.0, 0.0));
  });
}

// A light moved: the rect light goes from the top right of the view to the
// bottom right, to (4, -5, -200). Camera rays see a light's shape, in its
// color (include/umbra/light/light_shapes.h), so the edit shows; it reaches
// the device as a new transform of the light, whose shape the device places
// again in its acceleration structure.
TEST(SessionTest, LightMovedBetweenFramesShowsInTheNextFrame) {
  ExpectEditedFrameMatchesFreshRender([](const pxr::UsdStageRefPtr& stage) {
    stage->GetAttributeAtPath(pxr::SdfPath("/World/lamp.xformOp:translate"))
        .Set(pxr::GfVec3d(4.0, -5.0, -200.0));
  });
}

// A prim removed and one added: the red square goes, and a triangle with no
// material, so the fallback material's gray, comes in the bottom right of the
// view. The edit reaches the device as a prototype removed, its instance with
// it, and a new prototype and instance.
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

// The stage whose frames are synced in order and jumped to: kEditedStage's
// camera, settings and backdrop, with what it holds animated over frames 1
// to 3, so that each frame a session syncs in order changes what the
// frame before left on the device. The green rect light moves down the
// right of the view; the red square moves from the bottom left to the top
// left; a blue triangle is visible at frame 2 alone; and two native
// instances of one red tile, which OpenUSD shares through a prototype, sit
// in the bottom right, the second of them hidden from frame 3.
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

// A frame does not depend on the sync's history: frame 3 of kAnimatedStage,
// rendered after a session synced and rendered frames 1 and 2 before it, in
// order, is the frame a fresh session renders when it jumps straight to it.
// The session in order holds, by frame 3, what the frames before left: ids
// its ledger gave the triangle that came and went, the hidden instance, a
// BVH refit around moved prims; the fresh one built all of it once. Nothing
// a sample computes may depend on that (Determinism in
// docs/architecture.md): a render node joins a distributed render at any
// frame, and its passes are merged with those of render nodes that synced
// every frame before. The images agree up to rounding, as a sample depends
// on its pixel, its index and the frame's number in the run alone, 0 for all
// of them (include/umbra/sampling/sampler.h), and only the order of the running
// means varies. Frame 1 must differ from frame 3, or the test would pass on a
// stage that does not move.
TEST(SessionTest, FrameSyncedInOrderMatchesFrameJumpedTo) {
  auto in_order = StageRender::Open(kAnimatedStage);
  ASSERT_TRUE(in_order.has_value()) << in_order.error().message();
  std::vector<std::vector<float>> first;
  for (const double time_code : {1.0, 2.0, 3.0}) {
    const auto rendered = (*in_order)->RenderFrame(time_code);
    ASSERT_TRUE(rendered.has_value()) << rendered.error().message();
    if (time_code == 1.0) {
      first = ImageOf(**in_order);
    }
  }
  const std::vector<std::vector<float>> synced = ImageOf(**in_order);

  auto jumped = StageRender::Open(kAnimatedStage);
  ASSERT_TRUE(jumped.has_value()) << jumped.error().message();
  const auto rendered = (*jumped)->RenderFrame(3.0);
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

// The stage of StageText under the orthographic camera, at `samples`
// samples per pixel, with no plane and `prims` added to /World instead.
std::string OrthographicStageWith(std::string_view prims, int samples = 4) {
  std::string stage =
      StageText(Projection::kOrthographic, std::nullopt, samples);
  const std::string_view world_end = "\n}\n\ndef Scope \"Render\"";
  const std::size_t at = stage.find(world_end);
  EXPECT_NE(at, std::string::npos);
  stage.insert(at, prims);
  return stage;
}

// The orthographic view is 20 tenths of a unit wide, 2 cm: the column
// `column` is centered at x = -1 + (column + 1/2) · 2/9 cm, and so is a row
// at y, from the bottom.
constexpr double kPixelUnits = 2.0 / static_cast<double>(kResolution);

// A plane across the view at kDistanceUnits in two faces, the left one
// (x < 0) and the right one, with the right one authored as a hole: the
// columns whose filter lies wholly left of x = 0 (up to column 3) show the
// plane, and those wholly right of it (from column 5) show nothing.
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

// A mesh whose topology cannot be triangulated has no surface: a face of
// two vertices, face vertex counts that add up to more indices than there
// are, and an index past the points. Each is left out, the sync warning
// once for them all with the first one's path and reason, and the render
// goes on with what else the stage holds, here nothing.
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
  const core::testing::LogCapture logged;
  const auto frame = (*render)->RenderFrame();
  const std::string lines = logged.Text();
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  EXPECT_TRUE(logged.TextAt(core::LogLevel::kWarning)
                  .contains("3 meshes are invalid, dropped"))
      << lines;
  for (const float value : PixelsOf(**render, "depth")) {
    EXPECT_EQ(value, std::numeric_limits<float>::infinity());
  }
}

// A point instancer of two copies of a tile 0.6 cm wide, one 250 cm in
// front of the camera through column 1 and one 300 cm through column 7,
// both on the middle row: each copy shows at its own distance, and the
// middle of the view, between them, shows nothing.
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

// An IES profile of type C: one horizontal angle, its candelas falling from
// 100 straight down to 50 sideways.
constexpr std::string_view kIesProfile = R"(IESNA:LM-63-2002
[TEST] umbra
TILT=NONE
1 1000 1 3 1 1 2 0 0 0
1 1 100
0 45 90
0
100 80 50
)";

// The prims of every kind a stage may hold that this render does not show
// but syncs and commits: a light of each shape, one shaped by an IES
// profile and a dome guided by a portal; a mesh light; a material of
// MaterialX, and one whose inputs are of every type a parameter takes; a
// subdivision surface, diced; a mesh of no material, which is shaded by its
// displayColor; a mesh whose faces are bound to two materials by subsets;
// and a mesh whose texture coordinates are indexed per corner.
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

// With the USD component's debug lines on, a render of a stage that holds every
// kind of prim breaks down its load, its sync and its commit, in the lines
// docs/adr/0023-phases-are-timed-and-reported.md fixes: the prims of each type
// that synced, the dicing, the host copies, and what the commit added, its
// lights counted by shape, its materials by kind and the mesh of no material on
// its displayColor. A stage whose every prim is valid, its IES profile, subsets
// and indexed texture coordinates among them, syncs with no warning. The plane
// across the view still shows its albedo: the rest lies out of view.
TEST(SessionTest, DebugLinesBreakDownTheLoadTheSyncAndTheCommit) {
  auto render = StageRender::Open(OrthographicStageWith(kEveryKindOfPrim));
  ASSERT_TRUE(render.has_value()) << render.error().message();
  {
    std::ofstream ies((*render)->directory() / "lamp.ies");
    ies << kIesProfile;
  }
  core::LogFilter filter;
  filter.SetThreshold(core::LogComponent::kUsd, core::LogLevel::kDebug);
  std::optional<core::testing::LogCapture> logged(std::in_place, filter);
  const auto frame = (*render)->RenderFrame();
  const std::string lines = logged->Text();
  const std::size_t warnings = logged->CountAt(core::LogLevel::kWarning);
  logged.reset();
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  // The devices sample lights with an area alone, and spread an IES profile
  // evenly: the log says so of the sun, the sky, the mesh light and the lamp.
  for (const std::string_view expected : {
           "2 lights light no surface",
           "1 mesh light lights no surface",
           "1 light spreads the mean of its IES profile",
       }) {
    EXPECT_TRUE(lines.contains(expected)) << expected << " in:\n" << lines;
  }
  EXPECT_EQ(warnings, 3U) << lines;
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

// A plane whose edge sweeps the whole view during the shutter: at frame 1,
// with the shutter open from frame 0.5 to 1.5, the edge moves from
// x = -1 cm, where the plane fills the view, to x = 1 cm, where it leaves
// it. The plane lies right of its edge, so the pixel centered at x is
// covered once the edge has passed it, for the part (1 + x) / 2 of the
// shutter, and its albedo is ρ times that: ρ/2 in the middle column, less
// to the left and more to the right.
// At 256 samples per pixel, σ ≤ ρ/32, and the tolerance is 4σ.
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
  const auto frame = (*render)->RenderFrame(1.0);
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

// A light shaped by a file that is no IES profile is still a light: the
// sync warns, naming the file, and the render goes on without the profile.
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
  const core::testing::LogCapture logged;
  const auto frame = (*render)->RenderFrame();
  const std::string lines = logged.Text();
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  EXPECT_TRUE(logged.TextAt(core::LogLevel::kWarning).contains("broken.ies"))
      << lines;
}

// A point instancer whose copy moves across the middle column during the
// shutter blurs it: the middle pixel is covered for part of the shutter
// only, so its albedo lies strictly between black and ρ.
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
  const auto frame = (*render)->RenderFrame(1.0);
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  const std::vector<float> albedo = PixelsOf(**render, "albedo");
  ASSERT_EQ(albedo.size(), kResolution * kResolution * kNormalChannels);
  const float middle = albedo.at(IndexOf(kMiddle, kMiddle, kNormalChannels));
  EXPECT_GT(middle, 0.1F * kAlbedo);
  EXPECT_LT(middle, 0.9F * kAlbedo);
}

// A product var umbra does not render is left out of the product, with a
// warning that names it, and the vars it renders render as without it.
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
  const core::testing::LogCapture logged;
  const auto frame = (*render)->RenderFrame();
  const std::string lines = logged.Text();
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  EXPECT_TRUE(lines.contains("1 render var not supported")) << lines;
  EXPECT_TRUE(lines.contains("motionVector")) << lines;
  EXPECT_TRUE((*render)->Pixels("motion").empty());
  EXPECT_EQ((*render)->Pixels("depth").size(), kResolution * kResolution);
}

// A dome light whose texture does not resolve still lights the stage: the
// sync warns that its texture does not resolve, and the render goes on.
TEST(SessionTest, ADomeOfATextureThatDoesNotResolveWarnsAndRenders) {
  auto render = StageRender::Open(OrthographicStageWith(R"(
    def DomeLight "sky"
    {
        asset inputs:texture:file = @./missing.exr@
        token inputs:texture:format = "latlong"
    })"));
  ASSERT_TRUE(render.has_value()) << render.error().message();
  const core::testing::LogCapture logged;
  const auto frame = (*render)->RenderFrame();
  const std::string lines = logged.Text();
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  EXPECT_TRUE(lines.contains("missing.exr does not resolve")) << lines;
}

// Throws from inside OpenUSD whenever a stage's contents change, as a
// stage does when it loads a prim: what a failure deep in OpenUSD looks
// like to the code that called it.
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

  // The registration Revoke ends.
  pxr::TfNotice::Key key_;
};

// An exception thrown inside OpenUSD while the plan is read, as it loads
// the settings' prim, comes back as an error that carries its message:
// the delegate catches at its edge, so that the program that asked, built
// without exceptions, reports it instead of terminating.
TEST(SessionTest, AnExceptionInsideOpenUsdReadingThePlanIsAnError) {
  auto render = StageRender::Open(OrthographicStageWith(""));
  ASSERT_TRUE(render.has_value()) << render.error().message();
  const ThrowingListener listener;
  const auto plan = ReadRenderPlan((*render)->scene().string(), "");
  ASSERT_FALSE(plan.has_value());
  EXPECT_EQ(plan.error().code(), core::ErrorCode::kInternal);
  EXPECT_TRUE(plan.error().message().contains("listener failed"))
      << plan.error().message();
}

}  // namespace
}  // namespace umbra::delegate
