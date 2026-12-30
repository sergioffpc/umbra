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
// - A box lit through a small opening, with a guiding field
//   (include/umbra/render/backend/integrator/guided_bsdf.h) that Open PGL
//   trained toward the opening, and one that points away from the light on
//   purpose. Each guided image has the mean of the unguided one, within the
//   noise that the tests state. A field whose box lies elsewhere has nothing
//   to say, and leaves the image as it is unguided, within rounding. The
//   guiding var of the floor points at the opening, and is 0 in a frame
//   without a field.

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <oneapi/tbb/global_control.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <format>
#include <numbers>
#include <random>
#include <set>
#include <span>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "form_factors.h"
#include "spectral_noise.h"
#include "umbra/base/bridge/embree/embree.h"
#include "umbra/base/bridge/openpgl/field.h"
#include "umbra/base/colorimetry/color.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/pass/ray_counts.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/render/backend/guiding/field_arrays.h"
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
  // tiles are `image_tile_size` pixels a side, numbered in `order`.
  [[nodiscard]] std::vector<float> Render(
      const View& view, std::int32_t side, std::uint32_t samples,
      std::int32_t image_tile_size = contract::product::kImageTileSize.x(),
      contract::product::ImageTileOrder order =
          contract::product::ImageTileOrder::kHilbert) const {
    contract::pass::BatchLog unrecorded;
    return Render(view, {.side = side, .samples = samples, .order = order},
                  image_tile_size, unrecorded);
  }

  // Render, with the device guided by `field`, a guiding field that the
  // device copies after its commit, and with the samples of the frame
  // numbered `frame`.
  [[nodiscard]] std::vector<float> RenderGuided(
      const View& view, std::int32_t side, std::uint32_t samples,
      const render::backend::guiding::FieldArrays& field,
      std::uint32_t frame = 0) const {
    contract::pass::BatchLog unrecorded;
    return Render(
        view,
        {.side = side, .samples = samples, .frame = frame, .field = &field},
        contract::product::kImageTileSize.x(), unrecorded);
  }

  // The guiding var of every pixel of a square image of `side` pixels, as X,
  // Y and Z, with `samples` samples per pixel, in a frame guided by `field`,
  // or by none when it is null.
  [[nodiscard]] std::vector<float> RenderGuiding(
      const View& view, std::int32_t side, std::uint32_t samples,
      const render::backend::guiding::FieldArrays* UMBRA_NULLABLE field) const {
    contract::pass::BatchLog unrecorded;
    return Render(view,
                  {.side = side,
                   .samples = samples,
                   .field = field,
                   .source = contract::product::VarSource::kGuiding},
                  contract::product::kImageTileSize.x(), unrecorded);
  }

  // Render, with the samples of the frame numbered `frame`.
  [[nodiscard]] std::vector<float> RenderFrame(const View& view,
                                               std::int32_t side,
                                               std::uint32_t samples,
                                               std::uint32_t frame) const {
    contract::pass::BatchLog unrecorded;
    return Render(view, {.side = side, .samples = samples, .frame = frame},
                  contract::product::kImageTileSize.x(), unrecorded);
  }

  // The rays a device traces to render the image of `side` pixels a side
  // that Render renders, with `samples` samples per pixel.
  [[nodiscard]] contract::pass::RayCounts RaysOf(const View& view,
                                                 std::int32_t side,
                                                 std::uint32_t samples) const {
    contract::pass::BatchLog log;
    const std::vector<float> color =
        Render(view, {.side = side, .samples = samples},
               contract::product::kImageTileSize.x(), log);
    EXPECT_FALSE(color.empty());
    return log.rays();
  }

  // The light samples of `passes` passes of a learning phase, through a
  // square image of `side` pixels seen from `view`. The device's image tiles
  // are `image_tile_size` pixels a side. The passes are those from `skipped`
  // on, counted from the first pass of a learning phase.
  [[nodiscard]] std::vector<contract::pass::LightSample> Learn(
      const View& view, std::int32_t side, std::uint32_t passes,
      std::int32_t image_tile_size = contract::product::kImageTileSize.x(),
      std::uint32_t skipped = 0) const {
    CpuDevice device(base::identity::NumaNode{0},
                     {image_tile_size, image_tile_size});
    const auto committed = device.Commit(ChangesOf(view));
    EXPECT_TRUE(committed.has_value()) << committed.error().message();
    const contract::product::FrameParameters frame{
        .number = base::quantity::FrameIndex(0),
        .shutter = {},
        .camera = contract::prim::CameraId{0},
        .image = {.resolution = {side, side},
                  .window = {.first = {0, 0}, .end = {side, side}}},
        .samples_per_pixel = base::quantity::SampleCount(passes),
        .vars = {},
    };
    const base::quantity::PassIndex first =
        contract::pass::kLearningFirstPass + base::quantity::PassCount(skipped);
    auto samples = device.Learn(
        frame,
        {.first = first, .end = first + base::quantity::PassCount(passes)}, {});
    EXPECT_TRUE(samples.has_value()) << samples.error().message();
    return samples.value_or(std::vector<contract::pass::LightSample>());
  }

  // The X, Y and Z of every pixel of a square image of `side` pixels, seen
  // from `view`, as a learning trace of its pass 0 leaves them in its film.
  [[nodiscard]] std::vector<float> LearnColor(const View& view,
                                              std::int32_t side) const {
    CpuDevice device(base::identity::NumaNode{0},
                     contract::product::kImageTileSize);
    const auto committed = device.Commit(ChangesOf(view));
    EXPECT_TRUE(committed.has_value()) << committed.error().message();
    const auto pixels =
        static_cast<std::size_t>(side) * static_cast<std::size_t>(side);
    const std::array vars = {
        contract::product::FilmVar{
            .source = contract::product::VarSource::kColor,
            .pixels = {},
            .channels = base::quantity::ChannelCount(3),
        },
    };
    const contract::product::FrameParameters frame{
        .number = base::quantity::FrameIndex(0),
        .shutter = {},
        .camera = contract::prim::CameraId{0},
        .image = {.resolution = {side, side},
                  .window = {.first = {0, 0}, .end = {side, side}}},
        .samples_per_pixel = base::quantity::SampleCount(1),
        .vars = vars,
    };
    // The film: the count plane, then the color plane.
    std::vector<float> film(pixels + (3 * pixels), -1.0F);
    const auto samples = device.Learn(frame,
                                      {.first = base::quantity::PassIndex(0),
                                       .end = base::quantity::PassIndex(1)},
                                      film);
    EXPECT_TRUE(samples.has_value()) << samples.error().message();
    EXPECT_THAT(std::span(film).first(pixels), testing::Each(1.0F));
    return {film.begin() + static_cast<std::ptrdiff_t>(pixels), film.end()};
  }

 private:
  // A square image: its pixels a side, its samples per pixel, the number of
  // its frame, the guiding field of the frame, or none, the order of its
  // image tiles, and the var that it renders, of three channels.
  struct Image {
    std::int32_t side = 0;
    std::uint32_t samples = 0;
    std::uint32_t frame = 0;
    const render::backend::guiding::FieldArrays* UMBRA_NULLABLE field = nullptr;
    contract::product::ImageTileOrder order =
        contract::product::ImageTileOrder::kHilbert;
    contract::product::VarSource source = contract::product::VarSource::kColor;
  };

  // Render, with the device's batches counted into `log`.
  // The change set of the stage, with a camera placed by `view`. It views
  // the camera that `cameras_` holds, which it overwrites.
  [[nodiscard]] contract::prim::ChangeSet ChangesOf(const View& view) const {
    camera_to_world_ = {
        base::math::Transformd<base::math::Camera, base::math::World>() *
            view.placed * world_,
    };
    cameras_ = {
        contract::prim::Camera{
            .id = contract::prim::CameraId{0},
            .path = "/camera",
            .projection = contract::prim::Projection::kPerspective,
            .camera_to_world = camera_to_world_,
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
    changes.cameras.added = cameras_;
    return changes;
  }

  [[nodiscard]] std::vector<float> Render(const View& view, const Image& image,
                                          std::int32_t image_tile_size,
                                          contract::pass::BatchLog& log) const {
    CpuDevice device(base::identity::NumaNode{0},
                     {image_tile_size, image_tile_size});
    const auto committed = device.Commit(ChangesOf(view));
    EXPECT_TRUE(committed.has_value()) << committed.error().message();
    if (image.field != nullptr) {
      EXPECT_TRUE(device.Guide(image.field).has_value());
    }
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

  // Renders the camera of `device` and returns its var of `image.source`. The
  // device counts its batches into `log`.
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
            .source = image.source,
            .pixels = color,
            .channels = base::quantity::ChannelCount(3),
        },
    };
    const contract::product::FrameParameters frame{
        .number = base::quantity::FrameIndex(image.frame),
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
        .image_tile_order = image.order,
        .samples_per_pixel = base::quantity::SampleCount(samples),
        .vars = vars,
    };
    contract::pass::ImageTileCounter passes(frame.samples_per_pixel);
    std::array<contract::film::HostFilm, 1> films;
    const auto rendered = device.Render(frame, passes, films.front(), log);
    EXPECT_TRUE(rendered.has_value()) << rendered.error().message();
    // The film holds every pass of each of the device's image tiles, as each
    // pixel's count says.
    EXPECT_GT(
        contract::film::TakeFilms(films,
                                  contract::film::PlanFilm(frame).value_or(
                                      contract::film::FilmLayout()),
                                  {.counts = counts, .vars = vars}),
        base::quantity::ImageTilePassTotal());
    EXPECT_THAT(counts,
                testing::Each(testing::Eq(static_cast<float>(samples))));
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
  // The camera of the last change set, and where it is.
  mutable std::array<
      base::math::Transformd<base::math::Camera, base::math::World>, 1>
      camera_to_world_;
  mutable std::array<contract::prim::Camera, 1> cameras_;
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
// contract::product::kImageTileSize and 33 pixels, against image tiles of 64.
TEST_F(CpuPathTracerTest, IsTheSameImageWhateverTheImageTileSize) {
  Stage stage;
  stage.AddSquare(InWorld::Scaling(5.0, 5.0, 5.0));
  AddDisk(stage);
  const View view{
      .placed = InWorld::Translation(0.0, 0.0, 4.0) * Turn(0.0, kPi / 3.0),
  };
  const std::vector<float> whole = stage.Render(view, 40, 10, 64);
  for (const std::int32_t image_tile_size :
       {1, 7, contract::product::kImageTileSize.x(), 33}) {
    SCOPED_TRACE(image_tile_size);
    EXPECT_THAT(stage.Render(view, 40, 10, image_tile_size),
                testing::Pointwise(testing::FloatNear(1e-5F), whole));
  }
}

// The image is the same in every image tile order: a pixel draws its samples by
// its own position and pass, whichever thread renders it, and whenever. The
// case renders one scene row after row, in a spiral and along a Hilbert path,
// with image tiles of 7 pixels, which do not divide the image.
TEST_F(CpuPathTracerTest, IsTheSameImageInEveryImageTileOrder) {
  Stage stage;
  stage.AddSquare(InWorld::Scaling(5.0, 5.0, 5.0));
  AddDisk(stage);
  const View view{
      .placed = InWorld::Translation(0.0, 0.0, 4.0) * Turn(0.0, kPi / 3.0),
  };
  const std::vector<float> scanline = stage.Render(
      view, 40, 10, 7, contract::product::ImageTileOrder::kScanline);
  EXPECT_THAT(scanline, testing::Contains(testing::Gt(0.0F)));
  for (const contract::product::ImageTileOrder order :
       {contract::product::ImageTileOrder::kHilbert,
        contract::product::ImageTileOrder::kSpiral}) {
    SCOPED_TRACE(contract::product::ImageTileOrderLabel(order));
    EXPECT_THAT(stage.Render(view, 40, 10, 7, order),
                testing::Pointwise(testing::FloatNear(1e-5F), scanline));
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
       {5, 7, 13, contract::product::kImageTileSize.x(), 64}) {
    SCOPED_TRACE(image_tile_size);
    EXPECT_THAT(stage.Render(view, kSide, 1, image_tile_size),
                testing::Pointwise(testing::FloatNear(1e-5F), alone));
  }
}

// A box lit through a small opening. Its floor is the square from −1 to 1
// along X and Y. Its ceiling, 1 m above, has an opening of 0.2 m × 0.2 m at
// its middle, and its sides are open. The disk light lies 1 m above the
// ceiling. The light reaches the box only through the opening, and leaves it
// by the sides.
void AddBoxWithAnOpening(Stage& stage) {
  stage.AddSquare(InWorld());
  constexpr double kHalf = 0.1;
  constexpr double kWide = (1.0 - kHalf) / 2.0;
  for (const double side : {-1.0, 1.0}) {
    stage.AddSquare(InWorld::Scaling(kWide, 1.0, 1.0) *
                    InWorld::Translation(side * (kHalf + kWide), 0.0, 1.0));
    stage.AddSquare(InWorld::Scaling(kHalf, kWide, 1.0) *
                    InWorld::Translation(0.0, side * (kHalf + kWide), 1.0));
  }
  AddDisk(stage);
}

// The camera 0.1 m under the ceiling, looking down at the middle of the floor.
View UnderTheCeiling() {
  return {.placed = InWorld::Translation(0.0, 0.0, 0.9), .aperture = 1.0};
}

namespace openpgl = base::bridge::openpgl;

// Where the light of a field's training samples comes from.
enum class Lean : std::uint8_t {
  // From the opening, as in the box.
  kTowardTheOpening,
  // From a low angle on the side away from the opening, where the box has no
  // light: a field that points away from the light on purpose.
  kAwayFromTheLight,
};

// `count` samples on the floor of the box, drawn with `seed`. Half of them
// come from where `lean` says, with a light of 1, and half from directions
// drawn evenly over the half sphere above the floor, with a light of 0.01.
// Each claims the density of directions drawn evenly over the half sphere.
std::vector<openpgl::Sample> FloorSamples(std::size_t count, unsigned seed,
                                          Lean lean) {
  std::mt19937 generator(seed);
  std::uniform_real_distribution<float> uniform(0.0F, 1.0F);
  constexpr float kHalfSphere = 1.0F / (2.0F * std::numbers::pi_v<float>);
  std::vector<openpgl::Sample> samples;
  samples.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    const base::math::Pointf<base::math::World> point(
        (2.0F * uniform(generator)) - 1.0F, (2.0F * uniform(generator)) - 1.0F,
        0.0F);
    base::math::Vectorf<base::math::World> toward;
    float light = 1.0F;
    if (index % 2 == 1) {
      const float height = uniform(generator);
      const float ring = std::sqrt(1.0F - (height * height));
      const float angle = 2.0F * std::numbers::pi_v<float> * uniform(generator);
      toward = {ring * std::cos(angle), ring * std::sin(angle), height};
      light = 0.01F;
    } else if (lean == Lean::kTowardTheOpening) {
      toward = base::math::Pointf<base::math::World>(
                   (0.2F * uniform(generator)) - 0.1F,
                   (0.2F * uniform(generator)) - 0.1F, 1.0F) -
               point;
    } else {
      toward = {point.x() + 0.5F, point.y(), 0.2F};
    }
    const base::math::Normalization<base::math::World, float> normalized =
        base::math::Normalized(toward);
    samples.push_back({
        .position = point,
        .direction = normalized.direction,
        .light = light,
        .density = kHalfSphere,
        .distance = base::quantity::Meters<float>(1.0F),
    });
  }
  return samples;
}

// The field of the box, trained by Open PGL through its bridge in two rounds
// of 50,000 FloorSamples that lean as `lean` says. The samples and the field's
// box are those of the box with the opening, moved by `shift`. The field's box
// reaches 1 cm past the box with the opening on every side, as a run grows the
// box of its samples (src/coordinator/run/frame_learning.cc): rounding places
// some points of the floor a little below it, and the field answers there.
render::backend::guiding::FieldArrays TrainedField(
    Lean lean, const base::math::Vectorf<base::math::World>& shift = {}) {
  auto field = openpgl::Field::Create(
      {base::math::Pointf<base::math::World>(-1.01F, -1.01F, -0.01F) + shift,
       base::math::Pointf<base::math::World>(1.01F, 1.01F, 1.01F) + shift});
  EXPECT_TRUE(field.has_value()) << field.error().message();
  for (const unsigned seed : {1U, 2U}) {
    std::vector<openpgl::Sample> samples = FloorSamples(50'000, seed, lean);
    for (openpgl::Sample& sample : samples) {
      sample.position = sample.position + shift;
    }
    const auto trained = field->Train(samples);
    EXPECT_TRUE(trained.has_value()) << trained.error().message();
  }
  const auto bytes = field->Export();
  EXPECT_TRUE(bytes.has_value()) << bytes.error().message();
  auto arrays = render::backend::guiding::FieldArrays::Read(
      *bytes, openpgl::kLargestKappa);
  EXPECT_TRUE(arrays.has_value()) << arrays.error().message();
  return std::move(*arrays);
}

// What MatchesTheUnguidedMean found, over the frames.
struct MeanMatch {
  // The mean luminance of the unguided and of the guided images.
  double unguided = 0.0;
  double guided = 0.0;
  // The mean of the differences between the two, frame by frame, and its
  // standard error.
  double difference = 0.0;
  double error = 0.0;
};

// The images of the box with the opening, unguided and guided by `field`, in
// kMeanFrames frames of 32 × 32 pixels and 32 samples. Each frame draws other
// random numbers, so the difference between the means of its two images is
// one estimate of the bias, independent of the others. The standard error of
// their mean comes from their spread. The two images of a frame share most of
// their random numbers, so the difference is far less noisy than either
// image.
constexpr int kMeanFrames = 16;

MeanMatch MatchesTheUnguidedMean(
    const render::backend::guiding::FieldArrays& field) {
  Stage stage;
  AddBoxWithAnOpening(stage);
  std::vector<double> differences;
  MeanMatch match;
  for (std::uint32_t frame = 0; frame < kMeanFrames; ++frame) {
    const std::vector<float> unguided =
        stage.RenderFrame(UnderTheCeiling(), 32, 32, frame);
    const std::vector<float> guided =
        stage.RenderGuided(UnderTheCeiling(), 32, 32, field, frame);
    EXPECT_NE(guided, unguided);
    const double plain = MeanOf(LuminancesOf(unguided));
    const double led = MeanOf(LuminancesOf(guided));
    match.unguided += plain / kMeanFrames;
    match.guided += led / kMeanFrames;
    differences.push_back(led - plain);
  }
  match.difference = MeanOf(differences);
  double squares = 0.0;
  for (const double difference : differences) {
    squares +=
        (difference - match.difference) * (difference - match.difference);
  }
  match.error = std::sqrt(squares / (kMeanFrames - 1.0) / kMeanFrames);
  ::testing::Test::RecordProperty("unguided_mean",
                                  std::format("{:.4e}", match.unguided));
  ::testing::Test::RecordProperty("guided_mean",
                                  std::format("{:.4e}", match.guided));
  ::testing::Test::RecordProperty("mean_difference",
                                  std::format("{:.4e}", match.difference));
  ::testing::Test::RecordProperty("standard_error",
                                  std::format("{:.4e}", match.error));
  return match;
}

// How many standard errors the mean difference may lie from 0. With 16 frames,
// Student's t distribution says that a correct device lies farther by chance
// in about one run of 6,000.
constexpr double kMeanErrors = 5.0;

// A guided image has the mean of an unguided one, in the box lit through a
// small opening. The field learned where the light comes from: the opening.
TEST_F(CpuPathTracerTest, KeepsTheMeanWhenGuidedThroughASmallOpening) {
  const MeanMatch match =
      MatchesTheUnguidedMean(TrainedField(Lean::kTowardTheOpening));
  EXPECT_GT(match.unguided, 0.0);
  EXPECT_NEAR(match.difference, 0.0, kMeanErrors * match.error);
}

// A field that points away from the light costs noise, and keeps the mean.
// The case is the box with the opening, with a field that sends its bounces
// low, away from the opening, where the box has no light.
TEST_F(CpuPathTracerTest, KeepsTheMeanWhenAFieldPointsAwayFromTheLight) {
  const MeanMatch match =
      MatchesTheUnguidedMean(TrainedField(Lean::kAwayFromTheLight));
  EXPECT_GT(match.unguided, 0.0);
  EXPECT_NEAR(match.difference, 0.0, kMeanErrors * match.error);
}

// Where the field has nothing to say, the bounces draw from the BSDF alone,
// along the paths of the unguided image. The two images then differ only by
// rounding: each render folds its passes into the film in batches whose sizes
// follow its own timing. That is a few parts in 10 million of these pixels,
// which are about 1e-3, so 1e-8 holds them. A guided bounce would change them
// by about 1e-4. The case is the box with the opening, with a field whose box
// lies far from it.
TEST_F(CpuPathTracerTest, IsTheUnguidedImageWhereTheFieldHasNothing) {
  const render::backend::guiding::FieldArrays elsewhere =
      TrainedField(Lean::kTowardTheOpening,
                   base::math::Vectorf<base::math::World>(10.0F, 10.0F, 10.0F));
  Stage stage;
  AddBoxWithAnOpening(stage);
  EXPECT_THAT(
      stage.RenderGuided(UnderTheCeiling(), 16, 16, elsewhere),
      testing::Pointwise(testing::FloatNear(1e-8F),
                         stage.RenderFrame(UnderTheCeiling(), 16, 16, 0)));
}

// The main direction of the field in each pixel of `guiding`, the X, Y and Z
// of a guiding var, brought back to length 1. A pixel of 0 has none, and
// fails the test.
std::vector<base::math::Directionf<base::math::World>> DirectionsOf(
    const std::vector<float>& guiding) {
  std::vector<base::math::Directionf<base::math::World>> directions;
  for (std::size_t pixel = 0; pixel + 2 < guiding.size(); pixel += 3) {
    const base::math::Vectorf<base::math::World> mean(
        guiding.at(pixel), guiding.at(pixel + 1), guiding.at(pixel + 2));
    EXPECT_GT(base::math::Length(mean), 0.5F) << "pixel " << pixel / 3;
    directions.push_back(base::math::Normalized(mean).direction);
  }
  return directions;
}

// The guiding var shows where the field expects light: on the floor of the
// box, at the opening. The camera sees the floor within 0.45 m of its middle,
// and the opening is 1 m above it, so the direction to the opening leans at
// most 33° from straight up. A region's lobes fit the samples of all of its
// part of the floor, so each pixel leans a little more: its Z is above 0.75,
// within 41°. Over the image, the directions lean to every side alike, and
// their mean points straight up within 10°: its Z is above 0.98 of its
// length. The field that points away from the light shows that too: its lobe
// leans low, away from the opening, so the mean of its directions leans more
// than 30° from straight up, with a Z below 0.87 of its length.
TEST_F(CpuPathTracerTest, ShowsTheFieldPointingAtTheOpening) {
  Stage stage;
  AddBoxWithAnOpening(stage);
  const render::backend::guiding::FieldArrays toward =
      TrainedField(Lean::kTowardTheOpening);
  base::math::Vectorf<base::math::World> sum;
  for (const auto& direction :
       DirectionsOf(stage.RenderGuiding(UnderTheCeiling(), 16, 4, &toward))) {
    EXPECT_GT(direction.z(), 0.75F);
    sum = sum + direction.AsVector();
  }
  EXPECT_GT(base::math::Normalized(sum).direction.z(), 0.98F);
  const render::backend::guiding::FieldArrays away =
      TrainedField(Lean::kAwayFromTheLight);
  base::math::Vectorf<base::math::World> low;
  for (const auto& direction :
       DirectionsOf(stage.RenderGuiding(UnderTheCeiling(), 16, 4, &away))) {
    low = low + direction.AsVector();
  }
  EXPECT_LT(base::math::Normalized(low).direction.z(), 0.87F);
}

// A frame without a field renders its guiding var black, and does not fail.
TEST_F(CpuPathTracerTest, ShowsNoGuidingInAFrameWithoutAField) {
  Stage stage;
  AddBoxWithAnOpening(stage);
  EXPECT_THAT(stage.RenderGuiding(UnderTheCeiling(), 16, 4, nullptr),
              testing::Each(0.0F));
}

// The light samples of `samples` in a fixed order, to compare two sets
// whatever order the threads kept them in.
std::vector<contract::pass::LightSample> Sorted(
    std::vector<contract::pass::LightSample> samples) {
  const auto key = [](const contract::pass::LightSample& sample) {
    return std::tuple(sample.position.x(), sample.position.y(),
                      sample.position.z(), sample.direction.x(),
                      sample.direction.y(), sample.direction.z(), sample.light,
                      sample.density, sample.distance.Value());
  };
  std::ranges::sort(samples, {}, key);
  return samples;
}

// A learning phase keeps a sample of each bounce, with the light that came
// back along its direction and how far that light came from. The case is the
// wide ground under the disk light, 2 m above it, seen from above. A bounce
// off the ground either meets the disk, 2 m up, or leaves by the sky, which
// sends no light. So a sample with light lies 2 m below the disk along its
// direction, and one that left by the sky has no light and an infinite
// distance.
TEST_F(CpuPathTracerTest, KeepsTheLightOfEachBounceAndWhereItCameFrom) {
  Stage stage;
  stage.AddSquare(InWorld::Scaling(5.0, 5.0, 5.0));
  AddDisk(stage);
  constexpr std::int32_t kSide = 16;
  constexpr std::uint32_t kPasses = 4;
  const std::vector<contract::pass::LightSample> samples = stage.Learn(
      {.placed = InWorld::Translation(0.0, 0.0, 1.5), .aperture = 1.0}, kSide,
      kPasses);
  ASSERT_FALSE(samples.empty());
  EXPECT_LE(samples.size(),
            kSide * kSide * kPasses * contract::pass::kMostSampledBounces);
  std::size_t lit = 0;
  std::size_t escaped = 0;
  for (const contract::pass::LightSample& sample : samples) {
    ASSERT_TRUE(contract::pass::IsLightSample(sample));
    if (std::isinf(sample.distance.Value())) {
      ++escaped;
      EXPECT_EQ(sample.light, 0.0F);
    } else if (sample.light > 0.0F) {
      ++lit;
      EXPECT_NEAR(sample.position.z() +
                      (sample.distance.Value() * sample.direction.z()),
                  2.0F, 1e-3F);
    }
  }
  EXPECT_GT(lit, 0U);
  EXPECT_GT(escaped, 0U);
}

// A closed box of white walls, which send back all of the light, around a
// small disk light. Most paths bounce far more often than
// kMostSampledBounces times before they meet the light.
void AddClosedBoxAroundALight(Stage& stage) {
  for (const InWorld& turn : {
           InWorld(),
           Turn(kPi, 0.0),
           Turn(kPi / 2.0, 0.0),
           Turn(-kPi / 2.0, 0.0),
           Turn(0.0, kPi / 2.0),
           Turn(0.0, -kPi / 2.0),
       }) {
    stage.AddSquare(InWorld::Translation(0.0, 0.0, 1.0) * turn, 0.0F,
                    Look::kWhite);
  }
  stage.AddLight(contract::prim::Light::Disk{.radius = Meters(0.05)},
                 InWorld::Translation(0.0, 0.0, -0.5));
}

// A path keeps a light sample of each of its first kMostSampledBounces
// bounces, and none of the later ones. So a learning render keeps at most
// that many samples of each path: the room that every device makes for them
// (render::backend::integrator::LightSampleRoom). The case is the closed box
// around the light, where most paths fill their records.
TEST_F(CpuPathTracerTest, KeepsTheSamplesOfThePathsFirstBouncesAlone) {
  Stage stage;
  AddClosedBoxAroundALight(stage);
  constexpr std::int32_t kSide = 16;
  constexpr std::uint32_t kPasses = 4;
  constexpr std::size_t kRoom = std::size_t{kSide} * kSide * kPasses *
                                contract::pass::kMostSampledBounces;

  const std::vector<contract::pass::LightSample> samples =
      stage.Learn(UnderTheCeiling(), kSide, kPasses);

  EXPECT_LE(samples.size(), kRoom);
  // Most paths fill their records.
  EXPECT_GT(samples.size(), kRoom * 3 / 4);
}

// The samples of a learning phase are the same whatever the image tiles, so
// whatever the threads that trace them: no sample depends on which thread
// traced its path, or on the order in which the threads finished. The case is
// the box with the opening, at image tiles of 16 and of 5 pixels.
TEST_F(CpuPathTracerTest, KeepsTheSameSamplesWhateverTheImageTileSize) {
  Stage stage;
  AddBoxWithAnOpening(stage);
  const std::vector<contract::pass::LightSample> samples =
      stage.Learn(UnderTheCeiling(), 24, 4, 16);
  ASSERT_FALSE(samples.empty());
  EXPECT_EQ(Sorted(stage.Learn(UnderTheCeiling(), 24, 4, 5)), Sorted(samples));
}

// A learning render keeps the same samples on any number of threads. Each
// thread puts its samples in places of the output that no other thread writes,
// so none is lost and none is kept twice, however many threads trace at once.
// The case is the closed box around the light, in image tiles of 5 pixels, so
// that every thread has image tiles to trace. There most paths keep every
// sample that they have room for. So a sample that a thread put outside its
// own places would land on another thread's sample, and replace it. One
// thread traces the box, then 2, then 3, then every thread of the machine.
TEST_F(CpuPathTracerTest, KeepsTheSameSamplesOnAnyNumberOfThreads) {
  Stage stage;
  AddClosedBoxAroundALight(stage);
  constexpr std::int32_t kSide = 24;
  constexpr std::uint32_t kPasses = 4;
  constexpr std::size_t kRoom = std::size_t{kSide} * kSide * kPasses *
                                contract::pass::kMostSampledBounces;
  // The samples that the device keeps when oneTBB lets `threads` threads
  // work at once, the calling one included.
  const auto traced_by = [&stage](std::size_t threads) {
    const tbb::global_control limit(
        tbb::global_control::max_allowed_parallelism, threads);
    return Sorted(stage.Learn(UnderTheCeiling(), kSide, kPasses, 5));
  };
  const std::vector<contract::pass::LightSample> alone = traced_by(1);
  ASSERT_GT(alone.size(), kRoom * 3 / 4);
  // Each number of threads once. The machine says 0 threads when it does not
  // know how many it has.
  const std::set<std::size_t> more{
      2, 3, std::max<std::size_t>(2, std::thread::hardware_concurrency())};
  for (const std::size_t threads : more) {
    EXPECT_EQ(traced_by(threads), alone) << threads << " threads";
  }
}

// A learning render keeps every sample of an output that is full, where the
// places of each image tile touch those of the next. Russian roulette ends
// some paths before they have kept all their samples, so an image of many
// paths never fills its output. The case is the closed box around the light, in
// an image of 2 × 2 pixels at one pass: four paths. The test takes the first
// pass at which each of the four keeps kMostSampledBounces samples. It traces
// that pass in one image tile, and then in four image tiles of one pixel, whose
// places are full to their last one. A thread that wrote one place outside
// its own would replace a sample there.
TEST_F(CpuPathTracerTest, KeepsEverySampleOfAnOutputThatIsFull) {
  Stage stage;
  AddClosedBoxAroundALight(stage);
  constexpr std::int32_t kSide = 2;
  constexpr std::size_t kRoom =
      std::size_t{kSide} * kSide * contract::pass::kMostSampledBounces;
  constexpr std::uint32_t kPassesTried = 256;
  std::vector<contract::pass::LightSample> together;
  std::uint32_t pass = 0;
  for (; pass < kPassesTried; ++pass) {
    together = stage.Learn(UnderTheCeiling(), kSide, 1, kSide, pass);
    if (together.size() == kRoom) {
      break;
    }
  }
  ASSERT_EQ(together.size(), kRoom)
      << "no pass of the first " << kPassesTried << " fills the output";
  const std::vector<contract::pass::LightSample> apart =
      stage.Learn(UnderTheCeiling(), kSide, 1, 1, pass);
  EXPECT_EQ(Sorted(apart), Sorted(together));
}

// A learning trace leaves its colors in the film it is given, as a render of
// the same passes does: a display can show the small image. The case is the
// box with the opening, at pass 0, which both trace with the same random
// numbers.
TEST_F(CpuPathTracerTest, LeavesTheColorsOfTheSmallImageInItsFilm) {
  Stage stage;
  AddBoxWithAnOpening(stage);
  const std::vector<float> rendered = stage.Render(UnderTheCeiling(), 16, 1);
  const std::vector<float> learned = stage.LearnColor(UnderTheCeiling(), 16);
  ASSERT_EQ(learned.size(), rendered.size());
  EXPECT_THAT(learned, testing::Pointwise(testing::FloatNear(1e-6F), rendered));
  EXPECT_THAT(learned, testing::Contains(testing::Gt(0.0F)));
}

// The light of a dome comes from infinitely far, and trains a field with
// lobes. The case is the wide ground under a dome of one color, seen from
// above. Every bounce off the ground leaves by the sky and meets the dome.
TEST_F(CpuPathTracerTest, LightFromADomeComesFromInfinitelyFarAndTrainsLobes) {
  Stage stage;
  stage.AddSquare(InWorld::Scaling(5.0, 5.0, 5.0));
  stage.AddLight(contract::prim::Light::Dome{}, InWorld());
  const std::vector<contract::pass::LightSample> samples = stage.Learn(
      {.placed = InWorld::Translation(0.0, 0.0, 1.5), .aperture = 1.0}, 32, 4);
  ASSERT_FALSE(samples.empty());
  std::vector<openpgl::Sample> training;
  for (const contract::pass::LightSample& sample : samples) {
    EXPECT_TRUE(std::isinf(sample.distance.Value()));
    EXPECT_GT(sample.light, 0.0F);
    training.push_back({
        .position = sample.position,
        .direction = base::math::Normalized(sample.direction).direction,
        .light = sample.light,
        .density = sample.density,
        .distance = sample.distance,
    });
  }
  auto field = openpgl::Field::Create(
      {base::math::Pointf<base::math::World>(-5.0F, -5.0F, -0.1F),
       base::math::Pointf<base::math::World>(5.0F, 5.0F, 0.1F)});
  ASSERT_TRUE(field.has_value()) << field.error().message();
  const auto trained = field->Train(training);
  ASSERT_TRUE(trained.has_value()) << trained.error().message();
  const auto bytes = field->Export();
  ASSERT_TRUE(bytes.has_value()) << bytes.error().message();
  const auto arrays = render::backend::guiding::FieldArrays::Read(
      *bytes, openpgl::kLargestKappa);
  ASSERT_TRUE(arrays.has_value()) << arrays.error().message();
  EXPECT_FALSE(arrays->View().lobes.empty());
}

}  // namespace
}  // namespace umbra::device::cpu
