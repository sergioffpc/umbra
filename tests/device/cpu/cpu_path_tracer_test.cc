// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the light that a CPU device renders (src/device/cpu/stages.h), from
// the prims that it receives to the film.
//
// The light of a single path has tests of its own:
// tests/render/backend/integrator/direct_light_test.cc, indirect_light_test.cc
// and path_throughput_test.cc. The tests here cover what the device adds to it:
// its BVHs, its shadow rays, the rays that a path goes on along, its table of
// lights and its film. Each test renders a scene of which something is known
// without a renderer:
//
// - A matte surface under a disk light. A surface that sends back the share ρ
//   of its light, under a light of luminance L, has the luminance ρ·L·F. F is
//   the form factor, the share of the surface's view that the light fills
//   (tests/render/backend/integrator/form_factors.h). For a disk of radius R,
//   straight above at the distance d, F is R²/(R² + d²). The ground is the only
//   surface, so no light bounces.
// - An object between the light and the surface. The surface is black.
// - The inside of a closed box of lights of luminance 1. Every pixel has a
//   luminance of 1: where it shows a light, where it shows a white surface, and
//   where white surfaces light one another. This is a white furnace
//   (tests/render/backend/integrator/white_furnace.h).
// - One scene at many sizes and places. The scene, camera included, is scaled,
//   turned and moved, and the image must stay the same, within a small
//   tolerance. Rounding grows with the size of the numbers, and could make a
//   surface shadow itself (include/umbra/base/math/reach.h). The samples of
//   each pixel are the same each time, so one lost shadow ray shows.
// - A rect light alone. A camera sees its light from the front, and black from
//   the back.
// - One scene, with camera rays traced alone and in packets of neighbors
//   (src/device/cpu/trace.h). A ray must meet the same thing both ways.
// - A wide ground seen from above. Each path meets the ground once and goes on
//   to the sky, so the number of rays that the device counts is known.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <numbers>
#include <span>
#include <vector>

#include "form_factors.h"
#include "spectral_noise.h"
#include "umbra/base/bridge/embree/embree.h"
#include "umbra/base/colorimetry/color.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/pass_counter.h"
#include "umbra/contract/pass/ray_counts.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/render/backend/material/base_color.h"
#include "umbra/render/backend/spectrum/uplift.h"

namespace umbra::device::cpu {
namespace {

using Meters = base::quantity::Meters<double>;
// A motion of the world: what places a prim after its own transform.
using InWorld = base::math::Transformd<base::math::World, base::math::World>;

constexpr double kPi = std::numbers::pi;

// The turn by `x_angle`, then `y_angle`, about X and Y, in radians.
InWorld Turn(double x_angle, double y_angle) {
  return InWorld::EulerRotation(base::quantity::Radians<double>(x_angle),
                                base::quantity::Radians<double>(y_angle),
                                base::quantity::Radians<double>(0.0));
}

// What a camera sees: the transform that places it, and the side of its
// square aperture for a focal length of 1 m.
struct View {
  InWorld placed;
  double aperture = 1.0;
};

// The material of a square.
enum class Look : std::uint8_t {
  // No material, so the square takes the fallback material.
  kFallback,
  // A material that sends back all of the light.
  kWhite,
};

// A stage of squares and lights. `world` places all of its prims.
class Stage {
 public:
  explicit Stage(const InWorld& world = InWorld()) : world_(world) {}
  Stage(const Stage&) = delete;
  Stage& operator=(const Stage&) = delete;
  Stage(Stage&&) = delete;
  Stage& operator=(Stage&&) = delete;
  ~Stage() = default;

  // Adds the square from −1 to 1 along X and Y, facing +Z, placed by
  // `placed`. The square's points are stored `away` meters from its own
  // origin along X. Its transform moves them back.
  void AddSquare(const InWorld& placed, float away = 0.0F,
                 Look look = Look::kFallback) {
    Square& square = squares_.emplace_back();
    square.points = {
        contract::prim::Float3{.value = {away - 1.0F, -1.0F, 0.0F},
                               .padding = 0.0F},
        contract::prim::Float3{.value = {away + 1.0F, -1.0F, 0.0F},
                               .padding = 0.0F},
        contract::prim::Float3{.value = {away + 1.0F, 1.0F, 0.0F},
                               .padding = 0.0F},
        contract::prim::Float3{.value = {away - 1.0F, 1.0F, 0.0F},
                               .padding = 0.0F},
    };
    square.samples = {square.points};
    square.to_world = {
        base::math::Transformd<base::math::Object, base::math::World>::
                Translation(-static_cast<double>(away), 0.0, 0.0) *
            placed * world_,
    };
    square.instances = {
        contract::prim::Instance{.to_world = square.to_world, .primvars = {}}};
    contract::prim::Prototype& prototype = prototypes_.emplace_back();
    prototype.id = contract::prim::PrototypeId{
        static_cast<std::uint32_t>(prototypes_.size() - 1)};
    prototype.path = "/square";
    prototype.points = square.samples;
    prototype.triangles = kTriangles;
    prototype.source_faces = kSourceFaces;
    prototype.face_vertex_counts = kFaceVertexCounts;
    prototype.sidedness = contract::prim::Sidedness::kDoubleSided;
    prototype.instances = square.instances;
    if (look == Look::kWhite) {
      prototype.materials = kWhite;
    }
  }

  // Adds a white light of luminance 1, of `shape`, placed by `placed`.
  void AddLight(const contract::prim::Light::Shape& shape,
                const InWorld& placed) {
    PlacedLight& light = placed_lights_.emplace_back();
    light.to_world = {
        base::math::Transformd<base::math::Light, base::math::World>() *
            placed * world_,
    };
    light.instances = {
        contract::prim::LightInstance{
            .to_world = light.to_world,
            .primvars = {},
        },
    };
    contract::prim::Light& added = lights_.emplace_back();
    added.id =
        contract::prim::LightId{static_cast<std::uint32_t>(lights_.size() - 1)};
    added.path = "/light";
    added.shape = shape;
    added.instances = light.instances;
  }

  // The X, Y and Z of every pixel of a square image of `side` pixels. The image
  // is seen from `view`, with `samples` samples per pixel. The device's image
  // tiles are `image_tile_size` pixels a side.
  [[nodiscard]] std::vector<float> Render(
      const View& view, std::int32_t side, std::uint32_t samples,
      std::int32_t image_tile_size = kImageTileSize.x()) const {
    contract::pass::BatchLog unrecorded;
    return Render(view, {.side = side, .samples = samples}, image_tile_size,
                  unrecorded);
  }

  // The rays a device traces to render the image of `side` pixels a side
  // that Render renders, with `samples` samples per pixel.
  [[nodiscard]] contract::pass::RayCounts RaysOf(const View& view,
                                                 std::int32_t side,
                                                 std::uint32_t samples) const {
    contract::pass::BatchLog log;
    const std::vector<float> color = Render(
        view, {.side = side, .samples = samples}, kImageTileSize.x(), log);
    EXPECT_FALSE(color.empty());
    return log.rays();
  }

 private:
  // A square image: its pixels a side, and its samples per pixel.
  struct Image {
    std::int32_t side = 0;
    std::uint32_t samples = 0;
  };

  // Render, with the device's batches counted into `log`.
  [[nodiscard]] std::vector<float> Render(const View& view, const Image& image,
                                          std::int32_t image_tile_size,
                                          contract::pass::BatchLog& log) const {
    const std::array camera_to_world = {
        base::math::Transformd<base::math::Camera, base::math::World>() *
            view.placed * world_,
    };
    const std::array cameras = {
        contract::prim::Camera{
            .id = contract::prim::CameraId{0},
            .path = "/camera",
            .projection = contract::prim::Projection::kPerspective,
            .camera_to_world = camera_to_world,
            .focal_length = Meters(1.0),
            .aperture = {Meters(view.aperture), Meters(view.aperture)},
            .aperture_offset = {},
            .clipping_range = {Meters(1e-4), Meters(100.0)},
            .f_stop = 0.0,
            .focus_distance = Meters(1.0),
            .exposure_scale = 1.0F,
        },
    };
    contract::prim::ChangeSet changes;
    changes.ids.prototypes =
        contract::prim::IdCount<contract::prim::PrototypeId>(
            static_cast<std::uint32_t>(prototypes_.size()));
    changes.ids.lights = contract::prim::IdCount<contract::prim::LightId>(
        static_cast<std::uint32_t>(lights_.size()));
    changes.ids.materials =
        contract::prim::IdCount<contract::prim::MaterialId>(1);
    changes.ids.cameras = contract::prim::IdCount<contract::prim::CameraId>(1);
    changes.prototypes.added = prototypes_;
    changes.lights.added = lights_;
    changes.materials.added = kMaterials;
    changes.cameras.added = cameras;
    CpuDevice device(base::identity::NumaNode{0},
                     {image_tile_size, image_tile_size});
    const auto committed = device.Commit(changes);
    EXPECT_TRUE(committed.has_value()) << committed.error().message();
    return RenderFilm(device, image, log);
  }

  // A square's arrays, which its prototype views.
  struct Square {
    std::array<contract::prim::Float3, 4> points{};
    std::array<std::span<const contract::prim::Float3>, 1> samples;
    std::array<base::math::Transformd<base::math::Object, base::math::World>, 1>
        to_world;
    std::array<contract::prim::Instance, 1> instances;
  };
  // A light's arrays, which its record views.
  struct PlacedLight {
    std::array<base::math::Transformd<base::math::Light, base::math::World>, 1>
        to_world;
    std::array<contract::prim::LightInstance, 1> instances;
  };

  // Renders the camera of `device` and returns its color. The device counts
  // its batches into `log`.
  static std::vector<float> RenderFilm(CpuDevice& device, const Image& image,
                                       contract::pass::BatchLog& log) {
    const std::int32_t side = image.side;
    const std::uint32_t samples = image.samples;
    const auto pixels =
        static_cast<std::size_t>(side) * static_cast<std::size_t>(side);
    std::vector<float> color(3 * pixels);
    std::vector<float> counts(pixels);
    const std::array vars = {
        contract::product::FilmVar{
            .source = contract::product::VarSource::kColor,
            .pixels = color,
            .channels = base::quantity::ChannelCount(3),
        },
    };
    const contract::product::FrameParameters frame{
        .shutter = {},
        .camera = contract::prim::CameraId{0},
        .image =
            {
                .resolution = {side, side},
                .window =
                    {
                        .first = {0, 0},
                        .end = {side, side},
                    },
            },
        .samples_per_pixel = base::quantity::SampleCount(samples),
        .vars = vars,
    };
    contract::pass::PassCounter passes(frame.samples_per_pixel);
    std::array<contract::film::HostFilm, 1> films;
    const auto rendered = device.Render(frame, passes, films.front(), log);
    EXPECT_TRUE(rendered.has_value()) << rendered.error().message();
    EXPECT_EQ(
        contract::film::TakeFilms(films,
                                  contract::film::PlanFilm(frame).value_or(
                                      contract::film::FilmLayout()),
                                  {.counts = counts, .vars = vars}),
        base::quantity::PassCount(samples));
    return color;
  }

  // A square's topology: two triangles of one quad.
  static constexpr std::array kTriangles = {
      contract::prim::Triangle{0, 1, 2},
      contract::prim::Triangle{0, 2, 3},
  };
  static constexpr std::array<std::uint32_t, 2> kSourceFaces{};
  static constexpr std::array<std::uint32_t, 1> kFaceVertexCounts{4};
  // A material that sends back all of the light.
  static const std::array<contract::prim::Parameter, 1> kWhiteParameters;
  static const std::array<contract::prim::MaterialNode, 1> kWhiteNodes;
  static const std::array<contract::prim::MaterialNetwork, 1> kMaterials;
  static constexpr std::array kWhite = {contract::prim::MaterialId{0}};

  // What places the whole stage in the world.
  InWorld world_;
  // The arrays live in deques, whose items stay where they are as more are
  // added.
  std::deque<Square> squares_;
  std::deque<PlacedLight> placed_lights_;
  std::vector<contract::prim::Prototype> prototypes_;
  std::vector<contract::prim::Light> lights_;
};

const std::array<contract::prim::Parameter, 1> Stage::kWhiteParameters = {
    contract::prim::Parameter{
        .name = "diffuseColor",
        .value = base::colorimetry::Color{.rgb = {1.0F, 1.0F, 1.0F}},
    },
};
const std::array<contract::prim::MaterialNode, 1> Stage::kWhiteNodes = {
    contract::prim::MaterialNode{
        .name = "surface",
        .kind = contract::prim::ShaderKind::kMaterialX,
        .shader = "ND_UsdPreviewSurface_surfaceshader",
        .parameters = kWhiteParameters,
        .connections = {},
    },
};
const std::array<contract::prim::MaterialNetwork, 1> Stage::kMaterials = {
    contract::prim::MaterialNetwork{
        .id = contract::prim::MaterialId{0},
        .path = "/white",
        .nodes = kWhiteNodes,
        .surface = {.node = contract::prim::NodeIndex(0), .name = "out"},
    },
};

// The Y of each pixel of `color`.
std::vector<double> LuminancesOf(const std::vector<float>& color) {
  std::vector<double> luminances;
  for (std::size_t first = 0; first < color.size(); first += 3) {
    luminances.push_back(static_cast<double>(color.at(first + 1)));
  }
  return luminances;
}

// The mean of `luminances`.
double MeanOf(const std::vector<double>& luminances) {
  double sum = 0.0;
  for (const double luminance : luminances) {
    sum += luminance;
  }
  return sum / static_cast<double>(luminances.size());
}

// How far the mean of `samples` samples of `factor` may lie from `factor`.
// Each sample is at most `largest` before its wavelengths.
double ToleranceOf(double factor, double largest, double samples) {
  return render::backend::integrator::testing::FactorTolerance(
      factor, {
                  .largest = largest,
                  .spectral_deviation =
                      render::backend::integrator::testing::NoiseOf(
                          {.rgb = {1.0F, 1.0F, 1.0F}},
                          render::backend::spectrum::SpectralKind::kIlluminant)
                          .deviations.at(1),
                  .count = samples,
              });
}

// Embree, for the tests' devices.
class CpuPathTracerTest : public testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(embree_.has_value()); }

 private:
  decltype(base::bridge::embree::Initialize()) embree_ =
      base::bridge::embree::Initialize();
};

// A disk light of radius 1 m, 2 m above the origin, facing down.
void AddDisk(Stage& stage) {
  stage.AddLight(contract::prim::Light::Disk{.radius = Meters(1.0)},
                 InWorld::Translation(0.0, 0.0, 2.0));
}

// The camera 4 m from the origin, 60° off the vertical. It sees a patch of
// the ground less than a millimeter wide.
View AtTheOrigin() {
  return {
      .placed = InWorld::Translation(0.0, 0.0, 4.0) * Turn(0.0, kPi / 3.0),
      .aperture = 1e-4,
  };
}

// A matte surface under a disk light has the luminance ρ·L·F. The case is
// a wide ground below the disk, seen at the origin, where F is 0.2.
TEST_F(CpuPathTracerTest, MatchesTheFormFactorOfADisk) {
  Stage stage;
  stage.AddSquare(InWorld::Scaling(5.0, 5.0, 5.0));
  AddDisk(stage);
  constexpr std::int32_t kSide = 32;
  constexpr std::uint32_t kSamples = 256;
  const double luminance =
      MeanOf(LuminancesOf(stage.Render(AtTheOrigin(), kSide, kSamples)));
  // One sample of F is at most A / (π d²) = 1/4.
  constexpr double kFactor = 0.2;
  constexpr auto kAlbedo =
      static_cast<double>(render::backend::material::kFallbackBaseColor);
  EXPECT_NEAR(luminance / kAlbedo, kFactor,
              ToleranceOf(kFactor, 0.25, kSamples * kSide * kSide));
}

// A surface that no light reaches is black. The case is a ground no wider
// than the square above it. No light reaches the ground, even from another
// surface.
TEST_F(CpuPathTracerTest, IsBlackInTheShadow) {
  Stage stage;
  stage.AddSquare(InWorld());
  stage.AddSquare(InWorld::Translation(0.0, 0.0, 1.0));
  AddDisk(stage);
  EXPECT_THAT(stage.Render(AtTheOrigin(), 8, 64), testing::Each(0.0F));
}

// A scene without lights is black. The case is a wide ground alone.
TEST_F(CpuPathTracerTest, IsBlackWithoutLights) {
  Stage stage;
  stage.AddSquare(InWorld::Scaling(5.0, 5.0, 5.0));
  EXPECT_THAT(stage.Render(AtTheOrigin(), 8, 64), testing::Each(0.0F));
}

// A path traces one camera ray, and one ray after each surface it meets.
// The case is a wide ground with no light, seen from above. Each camera ray
// meets the ground, and the path goes on to the sky, which it leaves by. With
// no light, no path casts a shadow ray. So each sample traces two rays.
TEST_F(CpuPathTracerTest, CountsACameraAndABounceRayOfEachPathToTheSky) {
  Stage stage;
  stage.AddSquare(InWorld::Scaling(5.0, 5.0, 5.0));
  constexpr std::int32_t kSide = 8;
  constexpr std::uint32_t kSamples = 16;
  constexpr contract::pass::RayCount kSampled(kSide * kSide * kSamples);
  EXPECT_EQ(stage.RaysOf(AtTheOrigin(), kSide, kSamples),
            (contract::pass::RayCounts{
                .camera = kSampled,
                .bounce = kSampled,
                .shadow = contract::pass::RayCount(0),
            }));
}

// A path casts one shadow ray at each surface it meets, to the light it
// samples. The case is the ground under a disk light, seen from above. Each
// camera ray meets the ground, and casts one shadow ray to the disk. The path
// goes on, and its next ray meets the disk or leaves by the sky. Either ends
// it. So each sample traces three rays, one of each kind.
TEST_F(CpuPathTracerTest, CountsAShadowRayOfEachSurfaceUnderALight) {
  Stage stage;
  stage.AddSquare(InWorld::Scaling(5.0, 5.0, 5.0));
  AddDisk(stage);
  constexpr std::int32_t kSide = 8;
  constexpr std::uint32_t kSamples = 16;
  constexpr contract::pass::RayCount kSampled(kSide * kSide * kSamples);
  EXPECT_EQ(stage.RaysOf(AtTheOrigin(), kSide, kSamples),
            (contract::pass::RayCounts{
                .camera = kSampled,
                .bounce = kSampled,
                .shadow = kSampled,
            }));
}

// Every pixel inside a closed box of lights of luminance 1 has a luminance
// of 1. The case is a box 2 m wide of six lights that face in, with a
// tilted white square 0.6 m wide at its center. The walls are at least
// 0.7 m from the square, and their area is 24 m². So one sample is at most
// 24 / (π·0.7²).
TEST_F(CpuPathTracerTest, IsEvenInsideAClosedBoxOfLights) {
  Stage stage;
  const contract::prim::Light::Shape wall = contract::prim::Light::Rect{
      .width = Meters(2.0),
      .height = Meters(2.0),
      .texture = {},
  };
  const InWorld above = InWorld::Translation(0.0, 0.0, 1.0);
  for (const InWorld& turn : {
           InWorld(),
           Turn(kPi, 0.0),
           Turn(kPi / 2.0, 0.0),
           Turn(-kPi / 2.0, 0.0),
           Turn(0.0, kPi / 2.0),
           Turn(0.0, -kPi / 2.0),
       }) {
    stage.AddLight(wall, above * turn);
  }
  stage.AddSquare(InWorld::Scaling(0.3, 0.3, 0.3) * Turn(0.4, 0.3), 0.0F,
                  Look::kWhite);
  constexpr std::int32_t kSide = 32;
  constexpr std::uint32_t kSamples = 1024;
  const std::vector<double> luminances = LuminancesOf(stage.Render(
      {.placed = InWorld::Translation(0.0, 0.0, 0.9), .aperture = 1.0}, kSide,
      kSamples));
  constexpr double kLargest = 24.0 / (kPi * 0.49);
  EXPECT_NEAR(MeanOf(luminances), 1.0,
              ToleranceOf(1.0, kLargest, kSamples * kSide * kSide));
  // Each pixel alone holds too, with its own samples. So no part of the
  // image is off.
  const double tolerance = ToleranceOf(1.0, kLargest, kSamples);
  EXPECT_THAT(luminances, testing::Each(testing::DoubleNear(1.0, tolerance)));
}

// Every pixel inside a closed box of lights is 1, also where surfaces light
// one another. The case is the box of lights, with a channel of three white
// squares at its center: a floor and two walls. Every pixel is 1 only with
// the light that bounces. Direct light alone leaves the channel darker.
// A path may bounce many times, so no bound holds for one sample. The
// pixels, each a mean of its own samples, give the standard error of their
// mean.
TEST_F(CpuPathTracerTest, IsEvenInsideAClosedBoxOfLightsWhateverBounces) {
  Stage stage;
  const contract::prim::Light::Shape wall = contract::prim::Light::Rect{
      .width = Meters(2.0),
      .height = Meters(2.0),
      .texture = {},
  };
  const InWorld above = InWorld::Translation(0.0, 0.0, 1.0);
  for (const InWorld& turn : {
           InWorld(),
           Turn(kPi, 0.0),
           Turn(kPi / 2.0, 0.0),
           Turn(-kPi / 2.0, 0.0),
           Turn(0.0, kPi / 2.0),
           Turn(0.0, -kPi / 2.0),
       }) {
    stage.AddLight(wall, above * turn);
  }
  stage.AddSquare(
      InWorld::Scaling(0.15, 0.3, 1.0) * InWorld::Translation(0.0, 0.0, -0.3),
      0.0F, Look::kWhite);
  for (const double side : {-0.15, 0.15}) {
    stage.AddSquare(InWorld::Scaling(0.3, 0.3, 1.0) * Turn(0.0, kPi / 2.0) *
                        InWorld::Translation(side, 0.0, 0.0),
                    0.0F, Look::kWhite);
  }
  constexpr std::int32_t kSide = 32;
  constexpr std::uint32_t kSamples = 256;
  const std::vector<double> luminances = LuminancesOf(stage.Render(
      {.placed = InWorld::Translation(0.0, 0.0, 0.9), .aperture = 0.6}, kSide,
      kSamples));
  const double mean = MeanOf(luminances);
  double squares = 0.0;
  for (const double luminance : luminances) {
    squares += (luminance - mean) * (luminance - mean);
  }
  const auto pixels = static_cast<double>(luminances.size());
  const double error = std::sqrt(squares / (pixels - 1.0) / pixels);
  EXPECT_NEAR(mean, 1.0, 5.0 * error);
  EXPECT_LT(error, 0.01);
}

// A square and two lights above it, in a world placed by `world`. The
// square's points are stored `away` meters from its origin.
std::vector<float> RenderPlaced(const InWorld& world, float away = 0.0F) {
  Stage stage(world);
  stage.AddSquare(Turn(0.2, -0.3), away);
  stage.AddLight(
      contract::prim::Light::Rect{
          .width = Meters(1.0), .height = Meters(1.0), .texture = {}},
      InWorld::Translation(0.0, 0.0, 1.0));
  stage.AddLight(contract::prim::Light::Sphere{.radius = Meters(0.1)},
                 InWorld::Translation(-0.5, 0.4, 0.6));
  return stage.Render(
      {
          .placed = InWorld::Translation(0.0, 0.0, 4.0) * Turn(0.0, kPi / 4.0),
          .aperture = 0.15,
      },
      16, 64);
}

// A surface never shadows itself, at any scale or place. The cases scale
// the scene to a millimeter, a kilometer and the size of the Earth, each
// turned. Then they move it far from the origin of the world, and far from
// the origin of the object itself. One lost shadow ray takes more than 1%
// from a pixel of 64 samples, on average.
//
// The BSDF draws its directions about the normal, in a frame of its own. So
// a turn draws other directions from the same samples. The test therefore
// compares the turned scenes with the scene turned alone. A move draws the
// same directions. But a ray that grazes the edge of a light may meet the
// light in one place and miss it in the other. Such a ray adds at most 2%
// to its pixel.
TEST_F(CpuPathTracerTest, NeverShadowsItself) {
  const auto matches = [](const std::vector<float>& actual,
                          const std::vector<float>& expected, float tolerance) {
    for (std::size_t index = 0; index < expected.size(); ++index) {
      EXPECT_NEAR(actual.at(index), expected.at(index),
                  tolerance * expected.at(index));
    }
  };
  const InWorld turn = Turn(1.1, 2.0);
  const std::vector<float> turned = RenderPlaced(turn);
  EXPECT_THAT(LuminancesOf(turned), testing::Each(testing::Gt(0.0)));
  for (const double scale : {1e-3, 1e3, 6.4e6}) {
    SCOPED_TRACE(scale);
    matches(RenderPlaced(InWorld::Scaling(scale, scale, scale) * turn), turned,
            0.005F);
  }
  const std::vector<float> expected = RenderPlaced(InWorld());
  {
    SCOPED_TRACE("far from the origin of the world");
    matches(RenderPlaced(InWorld::Translation(100.0, -70.0, 40.0)), expected,
            0.02F);
  }
  {
    SCOPED_TRACE("far from the origin of the object");
    matches(RenderPlaced(InWorld(), 100.0F), expected, 0.02F);
  }
}

// A camera sees a light from its front, and a black shape from its back.
// The case is the light alone, 1 m in front of the camera. The whole image
// shows the side that emits, or the other side.
TEST_F(CpuPathTracerTest, ShowsTheFrontOfALight) {
  const contract::prim::Light::Shape wide = contract::prim::Light::Rect{
      .width = Meters(4.0),
      .height = Meters(4.0),
      .texture = {},
  };
  const View view{.placed = InWorld::Translation(0.0, 0.0, 1.0)};
  Stage front;
  front.AddLight(wide, Turn(kPi, 0.0));
  constexpr std::int32_t kSide = 16;
  constexpr std::uint32_t kSamples = 1024;
  EXPECT_NEAR(MeanOf(LuminancesOf(front.Render(view, kSide, kSamples))), 1.0,
              ToleranceOf(1.0, 1.0, kSamples * kSide * kSide));
  Stage back;
  back.AddLight(wide, InWorld());
  EXPECT_THAT(back.Render(view, kSide, 16), testing::Each(0.0F));
}

// The image is the same whatever the image tile size. The wavefront stages cut
// an image tile into blocks and waves. A pixel adds its samples in the same
// order whatever the cut. The case renders one scene with image tiles of 1, 7,
// kImageTileSize and 33 pixels, against image tiles of 64.
TEST_F(CpuPathTracerTest, IsTheSameImageWhateverTheImageTileSize) {
  Stage stage;
  stage.AddSquare(InWorld::Scaling(5.0, 5.0, 5.0));
  AddDisk(stage);
  const View view{
      .placed = InWorld::Translation(0.0, 0.0, 4.0) * Turn(0.0, kPi / 3.0),
  };
  const std::vector<float> whole = stage.Render(view, 40, 10, 64);
  for (const std::int32_t image_tile_size : {1, 7, kImageTileSize.x(), 33}) {
    SCOPED_TRACE(image_tile_size);
    EXPECT_THAT(stage.Render(view, 40, 10, image_tile_size),
                testing::Pointwise(testing::FloatNear(1e-5F), whole));
  }
}

// A camera ray meets the same thing whatever the rays traced with it
// (src/device/cpu/trace.h, IntersectPacket). The case is two turned squares, a
// sphere light, a cylinder light and the empty space around them, at one sample
// per pixel. So the rays of one packet meet squares, meet lights and miss.
// Image tiles of one pixel trace each ray alone, with 7 lanes unused. Image
// tiles of 5, 7 and 13 pixels leave some lanes of their last packet unused.
// Image tiles of 16 pixels fill packets of 4 × 2 pixels, but for the image
// tiles at the image's edge. An image tile of 64 holds the whole image, 45
// pixels wide, row by row.
TEST_F(CpuPathTracerTest, MeetsTheSameAloneAndInAPacket) {
  Stage stage;
  stage.AddSquare(InWorld::Scaling(0.3, 0.3, 0.3) * Turn(0.4, 0.3) *
                  InWorld::Translation(-0.5, -0.4, 0.0));
  stage.AddSquare(InWorld::Scaling(0.4, 0.2, 0.4) * Turn(-0.5, 0.7) *
                      InWorld::Translation(0.4, 0.5, -0.3),
                  0.0F, Look::kWhite);
  stage.AddLight(contract::prim::Light::Sphere{.radius = Meters(0.25)},
                 InWorld::Translation(0.5, -0.4, 0.2));
  stage.AddLight(contract::prim::Light::Cylinder{.length = Meters(0.6),
                                                 .radius = Meters(0.1)},
                 Turn(0.2, 0.5) * InWorld::Translation(-0.5, 0.5, 0.1));
  const View view{.placed = InWorld::Translation(0.0, 0.0, 2.0)};
  constexpr std::int32_t kSide = 45;
  const std::vector<float> alone = stage.Render(view, kSide, 1, 1);
  EXPECT_THAT(alone, testing::Contains(0.0F));
  EXPECT_THAT(alone, testing::Contains(testing::Gt(0.0F)));
  for (const std::int32_t image_tile_size :
       {5, 7, 13, kImageTileSize.x(), 64}) {
    SCOPED_TRACE(image_tile_size);
    EXPECT_THAT(stage.Render(view, kSide, 1, image_tile_size),
                testing::Pointwise(testing::FloatNear(1e-5F), alone));
  }
}

}  // namespace
}  // namespace umbra::device::cpu
