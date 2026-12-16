// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the light a CPU device renders (see src/device/cpu/stages.h), from
// a change set to the film.
//
// The estimator of one path has tests of its own (tests/integrator/
// direct_light_test.cc, indirect_light_test.cc and path_throughput_test.cc).
// These tests cover what the device adds to it: its BVHs, its shadow rays and
// the rays a path goes on along, its table of lights and its film.
//
// - A matte surface under a disk light has the luminance ρ L F, with ρ its
//   albedo, L the light's luminance and F the form factor R²/(R² + d²). The
//   ground is the only surface, so no light bounces.
// - Something between them leaves the surface black.
// - Inside a closed box of lights of luminance 1, every pixel has a luminance
//   of 1. That holds for the lights that the camera sees, for a white surface
//   that only receives their light, and for white surfaces that light one
//   another. It is a white furnace.
// - A surface must never shadow itself. A scene gives the same image when the
//   whole of it, camera included, is scaled, turned and moved. The samples of
//   each pixel are the same, so one lost shadow ray shows.
// - A camera sees a light from its front, and a black shape from its back.
//
// tests/integrator/form_factors.h owns form factors, and the tolerance of a
// mean of samples.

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
#include "umbra/core/quantity.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/change_set.h"
#include "umbra/device/color.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/image.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/embree/embree.h"
#include "umbra/material/base_color.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"
#include "umbra/spectrum/uplift.h"

namespace umbra::device::cpu {
namespace {

using Meters = core::Meters<double>;
// A motion of the world: what places a prim after its own transform.
using InWorld = math::Transformd<math::World, math::World>;

constexpr double kPi = std::numbers::pi;

// The turn by `x_angle`, then `y_angle`, about X and Y, in radians.
InWorld Turn(double x_angle, double y_angle) {
  return InWorld::EulerRotation(core::Radians<double>(x_angle),
                                core::Radians<double>(y_angle),
                                core::Radians<double>(0.0));
}

// What a camera sees: the transform that places it, and the side of its square
// aperture for a focal length of 1 m.
struct View {
  InWorld placed;
  double aperture = 1.0;
};

// The material of a square.
enum class Look : std::uint8_t {
  // None, so the fallback material's.
  kFallback,
  // One that sends back all of the light.
  kWhite,
};

// A stage of squares and lights, which all of its prims pass through `world`.
class Stage {
 public:
  explicit Stage(const InWorld& world = InWorld()) : world_(world) {}
  Stage(const Stage&) = delete;
  Stage& operator=(const Stage&) = delete;
  Stage(Stage&&) = delete;
  Stage& operator=(Stage&&) = delete;
  ~Stage() = default;

  // Adds the square from −1 to 1 along X and Y, facing +Z, placed by `placed`.
  // Its points are stored `away` meters from its own origin along X, and its
  // transform moves them back.
  void AddSquare(const InWorld& placed, float away = 0.0F,
                 Look look = Look::kFallback) {
    Square& square = squares_.emplace_back();
    square.points = {
        Float3{.value = {away - 1.0F, -1.0F, 0.0F}, .padding = 0.0F},
        Float3{.value = {away + 1.0F, -1.0F, 0.0F}, .padding = 0.0F},
        Float3{.value = {away + 1.0F, 1.0F, 0.0F}, .padding = 0.0F},
        Float3{.value = {away - 1.0F, 1.0F, 0.0F}, .padding = 0.0F},
    };
    square.samples = {square.points};
    square.to_world = {
        math::Transformd<math::Object, math::World>::Translation(
            -static_cast<double>(away), 0.0, 0.0) *
            placed * world_,
    };
    square.instances = {Instance{.to_world = square.to_world, .primvars = {}}};
    Prototype& prototype = prototypes_.emplace_back();
    prototype.id =
        PrototypeId{static_cast<std::uint32_t>(prototypes_.size() - 1)};
    prototype.path = "/square";
    prototype.points = square.samples;
    prototype.triangles = kTriangles;
    prototype.source_faces = kSourceFaces;
    prototype.face_vertex_counts = kFaceVertexCounts;
    prototype.sidedness = Sidedness::kDoubleSided;
    prototype.instances = square.instances;
    if (look == Look::kWhite) {
      prototype.materials = kWhite;
    }
  }

  // Adds a white light of luminance 1, of `shape`, placed by `placed`.
  void AddLight(const Light::Shape& shape, const InWorld& placed) {
    PlacedLight& light = placed_lights_.emplace_back();
    light.to_world = {
        math::Transformd<math::Light, math::World>() * placed * world_,
    };
    light.instances = {
        LightInstance{
            .to_world = light.to_world,
            .primvars = {},
        },
    };
    Light& added = lights_.emplace_back();
    added.id = LightId{static_cast<std::uint32_t>(lights_.size() - 1)};
    added.path = "/light";
    added.shape = shape;
    added.instances = light.instances;
  }

  // The X, Y and Z of every pixel of a square image of `side` pixels, seen
  // from `view` with `samples` samples a pixel, by a device whose tiles are
  // `tile_size` pixels a side.
  [[nodiscard]] std::vector<float> Render(
      const View& view, std::int32_t side, std::uint32_t samples,
      std::int32_t tile_size = kTileSize) const {
    const std::array camera_to_world = {
        math::Transformd<math::Camera, math::World>() * view.placed * world_,
    };
    const std::array cameras = {
        Camera{
            .id = CameraId{0},
            .path = "/camera",
            .projection = Projection::kPerspective,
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
    ChangeSet changes;
    changes.ids = {
        .prototypes = static_cast<std::uint32_t>(prototypes_.size()),
        .lights = static_cast<std::uint32_t>(lights_.size()),
        .materials = 1,
        .cameras = 1,
    };
    changes.prototypes.added = prototypes_;
    changes.lights.added = lights_;
    changes.materials.added = kMaterials;
    changes.cameras.added = cameras;
    CpuDevice device(0, tile_size);
    const auto committed = device.Commit(changes);
    EXPECT_TRUE(committed.has_value()) << committed.error().message();
    return RenderFilm(device, side, samples);
  }

 private:
  // A square's arrays, which its prototype views.
  struct Square {
    std::array<Float3, 4> points{};
    std::array<std::span<const Float3>, 1> samples;
    std::array<math::Transformd<math::Object, math::World>, 1> to_world;
    std::array<Instance, 1> instances;
  };
  // A light's arrays, which its record views.
  struct PlacedLight {
    std::array<math::Transformd<math::Light, math::World>, 1> to_world;
    std::array<LightInstance, 1> instances;
  };

  // Renders the camera of `device` and returns its color.
  static std::vector<float> RenderFilm(CpuDevice& device, std::int32_t side,
                                       std::uint32_t samples) {
    const auto pixels =
        static_cast<std::size_t>(side) * static_cast<std::size_t>(side);
    std::vector<float> color(3 * pixels);
    std::vector<float> counts(pixels);
    const std::array vars = {
        FilmVar{
            .source = VarSource::kColor,
            .pixels = color,
            .channels = 3,
        },
    };
    const FrameParameters frame{
        .shutter = {},
        .camera = CameraId{0},
        .image =
            {
                .resolution = {side, side},
                .window =
                    {
                        .x_min = 0,
                        .y_min = 0,
                        .x_end = side,
                        .y_end = side,
                    },
            },
        .samples_per_pixel = samples,
        .vars = vars,
    };
    PassCounter passes(samples);
    std::array<HostFilm, 1> films;
    BatchLog unrecorded;
    const auto rendered =
        device.Render(frame, passes, films.front(), unrecorded);
    EXPECT_TRUE(rendered.has_value()) << rendered.error().message();
    EXPECT_EQ(TakeFilms(films, PlanFilm(frame).value_or(FilmLayout()),
                        {.counts = counts, .vars = vars}),
              samples);
    return color;
  }

  // A square's topology: two triangles of one quad.
  static constexpr std::array kTriangles = {
      Triangle{0, 1, 2},
      Triangle{0, 2, 3},
  };
  static constexpr std::array<std::uint32_t, 2> kSourceFaces{};
  static constexpr std::array<std::uint32_t, 1> kFaceVertexCounts{4};
  // A material that sends back all of the light.
  static const std::array<Parameter, 1> kWhiteParameters;
  static const std::array<MaterialNode, 1> kWhiteNodes;
  static const std::array<MaterialNetwork, 1> kMaterials;
  static constexpr std::array kWhite = {MaterialId{0}};

  // What places the whole stage in the world.
  InWorld world_;
  // In deques, whose items stay where they are as more are added.
  std::deque<Square> squares_;
  std::deque<PlacedLight> placed_lights_;
  std::vector<Prototype> prototypes_;
  std::vector<Light> lights_;
};

const std::array<Parameter, 1> Stage::kWhiteParameters = {
    Parameter{
        .name = "diffuseColor",
        .value = Color{.rgb = {1.0F, 1.0F, 1.0F}},
    },
};
const std::array<MaterialNode, 1> Stage::kWhiteNodes = {
    MaterialNode{
        .name = "surface",
        .kind = ShaderKind::kMaterialX,
        .shader = "ND_UsdPreviewSurface_surfaceshader",
        .parameters = kWhiteParameters,
        .connections = {},
    },
};
const std::array<MaterialNetwork, 1> Stage::kMaterials = {
    MaterialNetwork{
        .id = MaterialId{0},
        .path = "/white",
        .nodes = kWhiteNodes,
        .surface = {.node = 0, .name = "out"},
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

// How far the mean of `samples` samples of `factor`, each at most `largest`
// before its wavelengths, may lie from it.
double ToleranceOf(double factor, double largest, double samples) {
  return integrator::testing::FactorTolerance(
      factor, {
                  .largest = largest,
                  .spectral_deviation = integrator::testing::NoiseOf(
                                            {.rgb = {1.0F, 1.0F, 1.0F}},
                                            spectrum::SpectralKind::kIlluminant)
                                            .deviations.at(1),
                  .count = samples,
              });
}

// Embree, for the tests' devices.
class CpuPathTracerTest : public testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(embree_.has_value()); }

 private:
  decltype(ext::embree::Initialize()) embree_ = ext::embree::Initialize();
};

// A disk light of radius 1 m, 2 m above the origin, facing down.
void AddDisk(Stage& stage) {
  stage.AddLight(Light::Disk{.radius = Meters(1.0)},
                 InWorld::Translation(0.0, 0.0, 2.0));
}

// The camera 4 m from the origin, 60° off the vertical, which sees a patch of
// the ground less than a millimeter wide.
View AtTheOrigin() {
  return {
      .placed = InWorld::Translation(0.0, 0.0, 4.0) * Turn(0.0, kPi / 3.0),
      .aperture = 1e-4,
  };
}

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
  constexpr auto kAlbedo = static_cast<double>(material::kFallbackBaseColor);
  EXPECT_NEAR(luminance / kAlbedo, kFactor,
              ToleranceOf(kFactor, 0.25, kSamples * kSide * kSide));
}

// The ground is no wider than the square above it, so no light reaches it,
// even from another surface.
TEST_F(CpuPathTracerTest, IsBlackInTheShadow) {
  Stage stage;
  stage.AddSquare(InWorld());
  stage.AddSquare(InWorld::Translation(0.0, 0.0, 1.0));
  AddDisk(stage);
  EXPECT_THAT(stage.Render(AtTheOrigin(), 8, 64), testing::Each(0.0F));
}

TEST_F(CpuPathTracerTest, IsBlackWithoutLights) {
  Stage stage;
  stage.AddSquare(InWorld::Scaling(5.0, 5.0, 5.0));
  EXPECT_THAT(stage.Render(AtTheOrigin(), 8, 64), testing::Each(0.0F));
}

// A box 2 m wide of six lights that face in, and a white square 0.6 m wide at
// its center, tilted. The walls are at least 0.7 m from the square, and their
// area is 24 m², so one sample is at most 24 / (π 0.7²).
TEST_F(CpuPathTracerTest, IsEvenInsideAClosedBoxOfLights) {
  Stage stage;
  const Light::Shape wall = Light::Rect{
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
  // Each pixel alone too, with its own samples: no part of the image is off.
  const double tolerance = ToleranceOf(1.0, kLargest, kSamples);
  EXPECT_THAT(luminances, testing::Each(testing::DoubleNear(1.0, tolerance)));
}

// The box of lights, and a channel of three white squares at its center: a
// floor and two walls, which light one another. Every pixel is still 1, but
// only with the light that bounces: direct light alone leaves the channel
// darker. A path may bounce many times, so no bound holds for one sample. The
// pixels, each a mean of its own samples, give the standard error of their
// mean.
TEST_F(CpuPathTracerTest, IsEvenInsideAClosedBoxOfLightsWhateverBounces) {
  Stage stage;
  const Light::Shape wall = Light::Rect{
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

// A square and two lights above it, in a world placed by `world`. The square's
// points are stored `away` meters from its origin.
std::vector<float> RenderPlaced(const InWorld& world, float away = 0.0F) {
  Stage stage(world);
  stage.AddSquare(Turn(0.2, -0.3), away);
  stage.AddLight(
      Light::Rect{.width = Meters(1.0), .height = Meters(1.0), .texture = {}},
      InWorld::Translation(0.0, 0.0, 1.0));
  stage.AddLight(Light::Sphere{.radius = Meters(0.1)},
                 InWorld::Translation(-0.5, 0.4, 0.6));
  return stage.Render(
      {
          .placed = InWorld::Translation(0.0, 0.0, 4.0) * Turn(0.0, kPi / 4.0),
          .aperture = 0.15,
      },
      16, 64);
}

// A millimeter, a kilometer and the size of the Earth, each turned; then far
// from the origin of the world, and far from the origin of the object itself.
// One lost shadow ray takes more than 1% from a pixel of 64 samples, on
// average.
//
// The BSDF draws its directions about the normal, in a frame of its own, so a
// turn draws other directions from the same samples: the turned scenes are
// compared with the scene turned alone. A move draws the same directions, but
// a ray that grazes the edge of a light may meet it in one place and miss it in
// the other; such a ray adds at most 2% to its pixel.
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

// The light alone, 1 m in front of the camera: all of the image shows the side
// that emits, or the other.
TEST_F(CpuPathTracerTest, ShowsTheFrontOfALight) {
  const Light::Shape wide = Light::Rect{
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

// The stages cut a tile into blocks and waves, and a pixel adds its samples in
// the same order whatever the cut.
TEST_F(CpuPathTracerTest, IsTheSameImageWhateverTheTileSize) {
  Stage stage;
  stage.AddSquare(InWorld::Scaling(5.0, 5.0, 5.0));
  AddDisk(stage);
  const View view{
      .placed = InWorld::Translation(0.0, 0.0, 4.0) * Turn(0.0, kPi / 3.0),
  };
  const std::vector<float> whole = stage.Render(view, 40, 10, 64);
  for (const std::int32_t tile_size : {1, 7, kTileSize, 33}) {
    SCOPED_TRACE(tile_size);
    EXPECT_THAT(stage.Render(view, 40, 10, tile_size),
                testing::Pointwise(testing::FloatNear(1e-5F), whole));
  }
}

}  // namespace
}  // namespace umbra::device::cpu
