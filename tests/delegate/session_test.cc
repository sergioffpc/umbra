// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a render end to end (include/umbra/delegate/session.h): a USD
// stage, written as text, opened in a Session on cpu0, synced through
// Hydra, committed to the device, its geometry, material and camera among
// it, and rendered by the render task into the session's render buffers
// (tests/delegate/stage_render.h). Each test of one frame compares the
// buffers with a value derived from the scene alone, by geometry or by
// symmetry, never with an image a render once gave.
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
// stage's units too. Their camera sits at the origin and looks down -Z.
// The stages of one frame render 9 × 9 pixels: an odd resolution puts the
// center of the middle column, column 4, on the camera's axis.

#include <gtest/gtest.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/types.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/common.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>

#include <algorithm>
#include <array>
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
constexpr std::array<std::string_view, 4> kEditedVars = {"color", "albedo",
                                                         "normal", "depth"};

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
// sample depends on its pixel, its index and the frame alone
// (include/umbra/device/sampler.h), so their images agree up to rounding only
// if the change set left the device holding the edited scene, no more and no
// less. The edit must show: frame 1, of the stage before it, differs from the
// fresh render somewhere, or the test would pass with the edit dropped.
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
  EXPECT_EQ(*second, FrameEnd::kRendered);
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
// color (include/umbra/device/light_shapes.h), so the edit shows; it reaches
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
        .Set(pxr::VtVec3fArray{pxr::GfVec3f(1.0F, -8.0F, -300.0F),
                               pxr::GfVec3f(8.0F, -8.0F, -300.0F),
                               pxr::GfVec3f(8.0F, -1.0F, -300.0F)});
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
// on its pixel, its index and the frame alone
// (include/umbra/device/sampler.h) and only the order of the running means
// varies. Frame 1 must differ from frame 3, or the test would pass on a
// stage that does not move.
TEST(SessionTest, FrameSyncedInOrderMatchesFrameJumpedTo) {
  auto in_order = StageRender::Open(kAnimatedStage);
  ASSERT_TRUE(in_order.has_value()) << in_order.error().message();
  std::vector<std::vector<float>> first;
  for (const double frame : {1.0, 2.0, 3.0}) {
    const auto rendered = (*in_order)->RenderFrame(frame);
    ASSERT_TRUE(rendered.has_value()) << rendered.error().message();
    ASSERT_EQ(*rendered, FrameEnd::kRendered) << "frame " << frame;
    if (frame == 1.0) {
      first = ImageOf(**in_order);
    }
  }
  const std::vector<std::vector<float>> synced = ImageOf(**in_order);

  auto jumped = StageRender::Open(kAnimatedStage);
  ASSERT_TRUE(jumped.has_value()) << jumped.error().message();
  const auto rendered = (*jumped)->RenderFrame(3.0);
  ASSERT_TRUE(rendered.has_value()) << rendered.error().message();
  ASSERT_EQ(*rendered, FrameEnd::kRendered);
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

}  // namespace
}  // namespace umbra::delegate
