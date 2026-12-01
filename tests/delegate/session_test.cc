// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a render end to end (include/umbra/delegate/session.h): a USD
// stage, written as text, opened in a Session on cpu0, synced through
// Hydra, committed to the device, its geometry, material and camera among
// it, and rendered by the render task into the session's render buffers
// (tests/delegate/stage_render.h). Each test compares the buffers with a
// value derived from the scene alone, by geometry or by symmetry, never
// with an image a render once gave.
//
// What a pixel holds today is what the CPU device's integrator gives it
// (include/umbra/device/film.h): each sample's camera ray is traced to its
// first hit, and the pixel keeps the mean, over its samples, of the base
// color of what the ray meets (black where it meets nothing), the distance
// along the ray to the hit, in meters, and the hit's geometric normal,
// facing the ray. A pixel's samples are spread over it by the pixel filter,
// a Blackman-Harris window 1.5 pixels wide, so 0.75 pixels on each side of
// its center (include/umbra/device/pixel_filter.h).
//
// The stages are in centimeters (metersPerUnit = 0.01), so that every
// distance the buffers hold, in meters, checks the conversion from the
// stage's units too. Their camera sits at the origin and looks down -Z,
// and they render 9 × 9 pixels: an odd resolution puts the center of the
// middle column, column 4, on the camera's axis.

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "stage_render.h"
#include "umbra/delegate/checkpoint.h"

namespace umbra::delegate {
namespace {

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
// Its settings render the color, albedo, normal and depth vars at
// `samples` samples per pixel.
std::string StageText(Projection projection, std::optional<double> plane_left,
                      int samples) {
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
      kFocalLength, kAperture, kAlbedo, plane, kResolution, samples);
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
  EXPECT_EQ(*frame, FrameEnd::kRendered);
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
// same and every pixel holds the plane's values exactly, up to rounding.
// Each is the scene's: the color and albedo are the diffuseColor, ρ, a
// neutral gray, which any conversion into ACEScg leaves as it is, since a
// change of RGB primaries keeps equal RGB, white, equal (with the adaptation
// of its white point); the depth is the plane's distance, 250 cm, so 2.5 m;
// and the normal is the plane's, +Z, which faces rays going down -Z.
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
      EXPECT_NEAR(color.at((pixel * kColorChannels) + channel), kAlbedo,
                  kRounding);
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
// column's color is the Monte Carlo estimate of ρ/2.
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
  const std::vector<float> color = PixelsOf(*render, "color");
  const std::vector<float> depth = PixelsOf(*render, "depth");
  ASSERT_EQ(depth.size(), kResolution * kResolution);
  const float sigma =
      kAlbedo / (2.0F * std::sqrt(static_cast<float>(kSamples)));
  for (std::size_t row = 0; row < kResolution; ++row) {
    for (std::size_t column = 0; column < kResolution; ++column) {
      const float red = color.at(IndexOf(column, row, kColorChannels));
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
// after d / cos θ = d·√(1 + tan²θ) along the ray, so depth grows towards
// the image's corners. A sample at screen offset (s_x, s_y) from the axis,
// on the plane z = -1 (include/umbra/device/camera_rays.h), has tan²θ =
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

}  // namespace
}  // namespace umbra::delegate
