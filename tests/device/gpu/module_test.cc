// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks that a GPU device, loaded through the GPU module, traces the same
// first hits as the CPU device. The depth, the geometric normal and the base
// color, as the albedo, agree in every pixel but a few on edges.
//
// The color of the two devices differs. A CPU device path traces direct and
// indirect light. A GPU device runs the placeholder
// (include/umbra/integrator/placeholder.h), which shows each base color as
// light. So the test computes that single-source code on the host, for the
// first hits of the CPU's device film, and compares the GPU's color with it.
// This checks the GPU's uplift, its wavelengths and its reduction to XYZ.
//
// The two devices trace with independent ray tracers: Embree on the CPU
// (src/device/cpu/trace.h), and OptiX on the GPU
// (src/device/gpu/backend/pipeline.h). Both start from the same single-source
// camera rays and the same sampler, so each sample's ray is the same on both.
// The scene holds every kind of geometry that a device traces:
// - instancing;
// - instances that move within the shutter;
// - points that deform within the shutter;
// - sphere and rect lights placed with a rotation.
// The two tracers share none of the code that handles these. If they agree,
// each has built its BVHs right. Each has carried rays through instance
// transforms, interpolated motion at each ray's time, and turned normals to
// world space right. An error in either would show as a region of pixels
// that differ, not as scattered edge pixels. The comparison is the
// integrator's test of two device films (tests/integrator/device_agreement.h).
//
// A second render compares the single-source camera rays
// (include/umbra/camera/camera_rays.h) as each compiler builds them. It looks
// through a thin lens, from a camera that moves within the shutter. The lens
// samples and the shutter's time take the branches of GenerateRay that a
// still pinhole leaves out. The depth of every pixel depends on where its
// rays leave the lens, and when.
//
// The base colors cover a material per prototype, a material per triangle, a
// prototype with none, and the lights' own colors. Each device looks them up
// through tables of its own.

#include "umbra/device/gpu/module.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "device_agreement.h"
#include "umbra/camera/camera_model.h"
#include "umbra/camera/camera_rays.h"
#include "umbra/core/quantity.h"
#include "umbra/device/change_set.h"
#include "umbra/device/color.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/device.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/gpu/module_abi.h"
#include "umbra/device/image.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/embree/embree.h"
#include "umbra/film/accumulation.h"
#include "umbra/integrator/camera_samples.h"
#include "umbra/integrator/placeholder.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"
#include "umbra/sampling/sampler.h"
#include "umbra/spectrum/spectral_tables.h"
#include "umbra/spectrum/uplift.h"

namespace umbra::device::gpu {
namespace {

// A length of a camera or a light, as render data holds it.
using Meters = core::Meters<double>;

using device::Float3;
using device::Triangle;

// A translation by (x, y, z), from `Space` to the world, for row vectors.
template <typename Space>
math::Transformd<Space, math::World> Translation(double x_offset,
                                                 double y_offset,
                                                 double z_offset) {
  const std::array<double, 16> numbers{
      1.0,      0.0,      0.0,      0.0,  //
      0.0,      1.0,      0.0,      0.0,  //
      0.0,      0.0,      1.0,      0.0,  //
      x_offset, y_offset, z_offset, 1.0,
  };
  return math::Transformd<Space, math::World>::FromRows(numbers);
}

// A rotation by `angle` radians about X, then a translation, from a light's
// space to the world, for row vectors.
math::Transformd<math::Light, math::World> RotationX(double angle,
                                                     double x_offset,
                                                     double y_offset,
                                                     double z_offset) {
  const double cosine = std::cos(angle);
  const double sine = std::sin(angle);
  const std::array<double, 16> numbers{
      1.0,      0.0,      0.0,      0.0,  //
      0.0,      cosine,   sine,     0.0,  //
      0.0,      -sine,    cosine,   0.0,  //
      x_offset, y_offset, z_offset, 1.0,
  };
  return math::Transformd<math::Light, math::World>::FromRows(numbers);
}

// A unit cube around the origin.
constexpr std::array<Float3, 8> kCubePoints = {
    Float3{.value = {-0.5F, -0.5F, -0.5F}},
    Float3{.value = {0.5F, -0.5F, -0.5F}},
    Float3{.value = {0.5F, 0.5F, -0.5F}},
    Float3{.value = {-0.5F, 0.5F, -0.5F}},
    Float3{.value = {-0.5F, -0.5F, 0.5F}},
    Float3{.value = {0.5F, -0.5F, 0.5F}},
    Float3{.value = {0.5F, 0.5F, 0.5F}},
    Float3{.value = {-0.5F, 0.5F, 0.5F}},
};
// The cube's 12 triangles, two per face, wound counterclockwise seen from
// outside.
constexpr std::array<Triangle, 12> kCubeTriangles = {
    Triangle{0, 2, 1}, Triangle{0, 3, 2}, Triangle{4, 5, 6}, Triangle{4, 6, 7},
    Triangle{0, 1, 5}, Triangle{0, 5, 4}, Triangle{3, 7, 6}, Triangle{3, 6, 2},
    Triangle{0, 4, 7}, Triangle{0, 7, 3}, Triangle{1, 2, 6}, Triangle{1, 6, 5},
};

// A ground quad, 20 meters wide, at y = 0.
constexpr std::array<Float3, 4> kGroundPoints = {
    Float3{.value = {-10.0F, 0.0F, -10.0F}},
    Float3{.value = {-10.0F, 0.0F, 10.0F}},
    Float3{.value = {10.0F, 0.0F, 10.0F}},
    Float3{.value = {10.0F, 0.0F, -10.0F}},
};
// The ground's two triangles.
constexpr std::array<Triangle, 2> kGroundTriangles = {
    Triangle{0, 1, 2},
    Triangle{0, 2, 3},
};

// The unit cube raised by `height` meters along y. It is the second motion
// sample of a cube whose points move up within the shutter.
constexpr std::array<Float3, 8> Raised(float height) {
  std::array<Float3, 8> points = kCubePoints;
  for (Float3& point : points) {
    point.value = point.value + math::Vectorf<math::Object>(0.0F, height, 0.0F);
  }
  return points;
}
// The deforming cube's points at the shutter's close, 0.3 meters up.
constexpr std::array<Float3, 8> kRaisedPoints = Raised(0.3F);

// The materials of the scene: a red UsdPreviewSurface, and a standard
// surface of blue base color at half its weight.
const std::array kRedParameters = {
    device::Parameter{
        .name = "diffuseColor",
        .value = device::Color{.rgb = {0.63F, 0.065F, 0.05F}},
    },
};
const std::array kBlueParameters = {
    device::Parameter{
        .name = "base_color",
        .value = device::Color{.rgb = {0.1F, 0.2F, 0.9F}},
    },
    device::Parameter{.name = "base", .value = 0.5F},
};
const std::array kRedNodes = {
    device::MaterialNode{
        .name = "surface",
        .kind = device::ShaderKind::kMaterialX,
        .shader = "ND_UsdPreviewSurface_surfaceshader",
        .parameters = kRedParameters,
        .connections = {},
    },
};
const std::array kBlueNodes = {
    device::MaterialNode{
        .name = "surface",
        .kind = device::ShaderKind::kMaterialX,
        .shader = "ND_standard_surface_surfaceshader",
        .parameters = kBlueParameters,
        .connections = {},
    },
};
const std::array kMaterials = {
    device::MaterialNetwork{
        .id = device::MaterialId{0},
        .path = "/Looks/Red",
        .nodes = kRedNodes,
        .surface = {.node = 0, .name = "out"},
    },
    device::MaterialNetwork{
        .id = device::MaterialId{1},
        .path = "/Looks/Blue",
        .nodes = kBlueNodes,
        .surface = {.node = 0, .name = "out"},
    },
};
// The ground is red. The cube's faces alternate red and blue, by the
// material of each triangle. The deforming cube has no material.
constexpr std::array kGroundMaterials = {device::MaterialId{0}};
constexpr std::array kCubeMaterials = {
    device::MaterialId{0},
    device::MaterialId{1},
};
constexpr std::array<std::uint32_t, 12> kCubeTriangleMaterials = {
    0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1,
};

// The colors of the lights of Scene, the sphere's and the rect's.
constexpr device::Color kSphereColor{.rgb = {1.0F, 0.9F, 0.7F}};
constexpr device::Color kRectColor{.rgb = {0.6F, 0.8F, 1.0F}};

// The samples per pixel of Render.
constexpr std::uint32_t kSamples = 4;

// The scene that both devices render:
// - a ground;
// - a cube placed three times, one of which moves within the shutter;
// - a cube whose points deform within the shutter;
// - a sphere light and a tilted rect light, each of its own color.
class Scene {
 public:
  // Fills the transforms and motion samples that the change set's views
  // point into.
  Scene() {
    still_ = {Translation<math::Object>(1.0, 0.5, 1.0)};
    other_ = {Translation<math::Object>(2.5, 0.5, -1.0)};
    moving_ = {
        Translation<math::Object>(-2.0, 0.5, 0.0),
        Translation<math::Object>(-1.0, 0.8, 0.0),
    };
    origin_ = {Translation<math::Object>(0.0, 0.0, 0.0)};
    deforming_at_ = {Translation<math::Object>(0.0, 0.5, -2.0)};
    sphere_at_ = {Translation<math::Light>(0.0, 3.0, 0.0)};
    rect_at_ = {RotationX(-0.5, 3.0, 2.5, -2.0)};
    camera_at_ = {Translation<math::Camera>(0.0, 1.0, 8.0)};
    moving_camera_at_ = {
        Translation<math::Camera>(0.0, 1.0, 8.0),
        Translation<math::Camera>(0.4, 1.2, 8.0),
    };
    cube_instances_ = {
        device::Instance{.to_world = still_, .primvars = {}},
        device::Instance{.to_world = other_, .primvars = {}},
        device::Instance{.to_world = moving_, .primvars = {}},
    };
    ground_instances_ = {
        device::Instance{.to_world = origin_, .primvars = {}},
    };
    deforming_instances_ = {
        device::Instance{.to_world = deforming_at_, .primvars = {}},
    };
    sphere_instances_ = {
        device::LightInstance{.to_world = sphere_at_, .primvars = {}},
    };
    rect_instances_ = {
        device::LightInstance{.to_world = rect_at_, .primvars = {}},
    };
    cube_keys_ = {kCubePoints};
    ground_keys_ = {kGroundPoints};
    deforming_keys_ = {kCubePoints, kRaisedPoints};
  }

  // The change set that adds the whole scene. Its views point into this
  // Scene, which must outlive it.
  [[nodiscard]] device::ChangeSet Changes() {
    prototypes_ = {
        Prototype(0, "/ground", ground_keys_, kGroundTriangles,
                  ground_instances_),
        Prototype(1, "/cube", cube_keys_, kCubeTriangles, cube_instances_),
        Prototype(2, "/deforming", deforming_keys_, kCubeTriangles,
                  deforming_instances_),
    };
    prototypes_.at(0).materials = kGroundMaterials;
    prototypes_.at(1).materials = kCubeMaterials;
    prototypes_.at(1).triangle_materials = kCubeTriangleMaterials;
    lights_ = {
        Light(0, "/sphere", device::Light::Sphere{.radius = Meters(0.4)},
              sphere_instances_),
        Light(1, "/rect",
              device::Light::Rect{
                  .width = Meters(2.0),
                  .height = Meters(1.0),
                  .texture = {},
              },
              rect_instances_),
    };
    lights_.at(0).color = kSphereColor;
    lights_.at(1).color = kRectColor;
    device::Camera camera;
    camera.path = "/camera";
    camera.camera_to_world = camera_at_;
    camera.focal_length = Meters(35.0);
    camera.aperture = {Meters(36.0), Meters(24.0)};
    camera.clipping_range = {Meters(0.1), Meters(1000.0)};
    cameras_ = {camera};
    device::ChangeSet changes;
    changes.ids = {.prototypes = 3, .lights = 2, .materials = 2, .cameras = 1};
    changes.prototypes.added = prototypes_;
    changes.lights.added = lights_;
    changes.materials.added = kMaterials;
    changes.cameras.added = cameras_;
    return changes;
  }
  // The change set of Changes, seen instead by a 35 mm camera at f/1. Its
  // lens is 1.75 cm in radius, focused on the still cube 7 m away. The
  // camera moves 0.4 m right and 0.2 m up within the shutter.
  [[nodiscard]] device::ChangeSet LensChanges() {
    device::ChangeSet changes = Changes();
    device::Camera& camera = cameras_.front();
    camera.camera_to_world = moving_camera_at_;
    camera.focal_length = Meters(0.035);
    camera.aperture = {Meters(0.036), Meters(0.024)};
    camera.f_stop = 1.0;
    camera.focus_distance = Meters(7.0);
    return changes;
  }

 private:
  // Prototype `number` at `path`, with the points of each motion sample, its
  // triangles and its instances.
  static device::Prototype Prototype(
      std::uint32_t number, std::string_view path,
      std::span<const std::span<const Float3>> points,
      std::span<const Triangle> triangles,
      std::span<const device::Instance> instances) {
    device::Prototype prototype;
    prototype.id = device::PrototypeId{number};
    prototype.path = path;
    prototype.points = points;
    prototype.triangles = triangles;
    prototype.instances = instances;
    return prototype;
  }

  // Light `number` at `path`, of `shape`, with its instances.
  static device::Light Light(std::uint32_t number, std::string_view path,
                             const device::Light::Shape& shape,
                             std::span<const device::LightInstance> instances) {
    device::Light light;
    light.id = device::LightId{number};
    light.path = path;
    light.shape = shape;
    light.instances = instances;
    return light;
  }

  // The transforms of each prototype's instance, one per motion sample.
  // `moving_` has two, so its instance moves within the shutter.
  std::vector<math::Transformd<math::Object, math::World>> still_, other_,
      moving_, origin_, deforming_at_;
  // The transforms of each light's instance.
  std::vector<math::Transformd<math::Light, math::World>> sphere_at_, rect_at_;
  // The camera's still transform, and the transforms of the camera of
  // LensChanges, one per motion sample.
  std::vector<math::Transformd<math::Camera, math::World>> camera_at_,
      moving_camera_at_;
  // The instances of each prototype.
  std::vector<device::Instance> cube_instances_, ground_instances_,
      deforming_instances_;
  // The instances of each light.
  std::vector<device::LightInstance> sphere_instances_, rect_instances_;
  // The points of each prototype, one span per motion sample. The deforming
  // cube has two.
  std::vector<std::span<const Float3>> cube_keys_, ground_keys_,
      deforming_keys_;
  // The prims the change set adds, kept for its views.
  std::vector<device::Prototype> prototypes_;
  std::vector<device::Light> lights_;
  std::vector<device::Camera> cameras_;
};

// The image: 200 × 130 pixels. Neither side is a power of two, so the test
// also compares how the devices index a data window whose rows are not
// aligned.
constexpr std::array<std::int32_t, 2> kResolution = {200, 130};
// The pixels of the image.
constexpr std::size_t kPixels =
    static_cast<std::size_t>(kResolution.at(0)) * kResolution.at(1);

// The render buffers of a render. On a GPU device, every var comes from the
// first hit alone:
// - the depth in meters, +∞ on a miss;
// - the normal in world space;
// - the base color as the albedo;
// - the color that the base color shows as light.
struct Buffers {
  std::vector<float> depth = std::vector<float>(kPixels);
  std::vector<float> normal = std::vector<float>(3 * kPixels);
  std::vector<float> color = std::vector<float>(3 * kPixels);
  std::vector<float> albedo = std::vector<float>(3 * kPixels);
};

// Renders the scene committed to `device` into new buffers. The device alone
// takes every pass, of frame `number` of a run. It renders 4 samples per
// pixel over a shutter from −0.25 to 0.25. Its device film merges into the
// buffers as the render pass merges it.
Buffers Render(device::Device& device, std::uint32_t number = 0) {
  Buffers buffers;
  const std::array vars = {
      device::FilmVar{
          .source = device::VarSource::kDepth,
          .pixels = buffers.depth,
          .channels = 1,
      },
      device::FilmVar{
          .source = device::VarSource::kNormal,
          .pixels = buffers.normal,
          .channels = 3,
      },
      device::FilmVar{
          .source = device::VarSource::kColor,
          .pixels = buffers.color,
          .channels = 3,
      },
      device::FilmVar{
          .source = device::VarSource::kAlbedo,
          .pixels = buffers.albedo,
          .channels = 3,
      },
  };
  const device::FrameParameters frame{
      .number = number,
      .shutter = {.open = -0.25, .close = 0.25},
      .camera = device::CameraId{0},
      .image =
          {
              .resolution = kResolution,
              .window =
                  {
                      .x_end = kResolution.at(0),
                      .y_end = kResolution.at(1),
                  },
          },
      .samples_per_pixel = kSamples,
      .vars = vars,
  };
  device::PassCounter passes(frame.samples_per_pixel);
  std::array<device::HostFilm, 1> films;
  device::BatchLog unrecorded;
  const auto rendered = device.Render(frame, passes, films.front(), unrecorded);
  EXPECT_TRUE(rendered.has_value()) << rendered.error().message();
  EXPECT_EQ(passes.taken(), passes.count());
  const auto layout = device::PlanFilm(frame);
  EXPECT_TRUE(layout.has_value());
  std::vector<float> counts(layout.has_value() ? layout->pixels : 0, 0.0F);
  EXPECT_EQ(device::TakeFilms(films, layout.value_or(device::FilmLayout()),
                              {.counts = counts, .vars = vars}),
            passes.count());
  return buffers;
}

// The device on the first GPU that the module describes. None when the GPU
// is not usable, or the device cannot be made.
std::unique_ptr<device::Device> UsableGpu(const Module& module) {
  const auto gpus = module.DescribeDevices();
  if (!gpus.has_value() || gpus->gpus.empty() ||
      gpus->gpus.front().usability != GpuUsability::kUsable) {
    return nullptr;
  }
  auto created = module.CreateDevice(gpus->gpus.front().ordinal);
  return created.has_value() ? *std::move(created) : nullptr;
}

// What a pixel's base color is the color of. It is a light's when it equals
// one of the scene's lights' colors, and a surface's otherwise.
spectrum::SpectralKind KindOf(const device::Color& base_color) {
  const auto is = [&](const device::Color& light) {
    return std::ranges::equal(
        base_color.rgb, light.rgb,
        [](float lhs, float rhs) { return std::abs(lhs - rhs) <= 1e-5F; });
  };
  return is(kSphereColor) || is(kRectColor)
             ? spectrum::SpectralKind::kIlluminant
             : spectrum::SpectralKind::kReflectance;
}

// The color that the placeholder gives frame `number` for the first hits of
// `films`, computed on the host. In each pixel, every sample meets the
// pixel's mean albedo. The GPU must render that color, except in the pixels
// whose samples meet more than one base color.
std::vector<float> PlaceholderColor(const Buffers& films,
                                    std::uint32_t number) {
  std::vector<std::byte> cache(sampling::kSamplerCacheSize);
  sampling::InitializeSamplerCache(cache);
  const auto tables = std::make_unique<spectrum::SpectralTables>();
  spectrum::InitializeSpectralTables(*tables);
  // The color depends on no camera ray. The trace below ignores the ray.
  Scene scene;
  const device::ChangeSet changes = scene.Changes();
  const camera::CameraModel camera = camera::MakeCameraModel(
      changes.cameras.added.front(),
      {
          .shutter = {.open = -0.25, .close = 0.25},
          .camera = device::CameraId{0},
          .image = {.resolution = kResolution, .window = {}},
          .samples_per_pixel = kSamples,
          .vars = {},
      });
  const integrator::PixelSampling sampling{
      .camera = &camera,
      .sampler_cache = cache.data(),
      .spectral_tables = tables.get(),
      .frame = number,
      .passes = {.first = 0, .end = kSamples},
  };
  std::vector<float> color;
  for (std::int32_t row = 0; row < kResolution.at(1); ++row) {
    for (std::int32_t column = 0; column < kResolution.at(0); ++column) {
      const std::size_t first = color.size();
      const device::Color base_color{
          .rgb =
              {
                  films.albedo.at(first),
                  films.albedo.at(first + 1),
                  films.albedo.at(first + 2),
              },
      };
      const film::PixelValue value =
          integrator::PlaceholderPixel(
              sampling, column, row,
              [&](const camera::CameraRay& /*ray*/) {
                return integrator::FirstHit{
                    .distance = core::Meters<float>(1.0F),
                    .base_color = base_color,
                    .kind = KindOf(base_color),
                };
              })
              .Mean();
      std::ranges::copy(value.color.xyz, std::back_inserter(color));
    }
  }
  return color;
}

// How closely the GPU's color must match the placeholder's on the host. A
// pixel whose samples meet two base colors shows the mean of two spectra,
// not the spectrum of their mean. Such pixels lie on the edges between the
// scene's colors, at most one in ten.
constexpr integrator::testing::Agreement kColorAgreement{
    .most_mismatches = kPixels / 10,
};

// How closely the device films must agree: to rounding, but for the edge
// pixels.
constexpr integrator::testing::Agreement kAgreement =
    integrator::testing::EdgeAgreement(kPixels);

// The GPU traces the first hits that the CPU traces. Its depth, normals and
// albedos match the CPU's within kAgreement. Its colors match the
// placeholder's on the host. The image is one where most rays hit.
TEST(GpuRenderTest, RendersTheFirstHitsOfTheCpuDevice) {
  auto module = Module::Load(UMBRA_GPU_MODULE_PATH);
  ASSERT_TRUE(module.has_value()) << module.error().message();
  const std::unique_ptr<device::Device> gpu = UsableGpu(*module);
  if (gpu == nullptr) {
    GTEST_SKIP() << "no usable GPU";
  }
  const auto embree = ext::embree::Initialize();
  ASSERT_TRUE(embree.has_value()) << embree.error().message();
  device::cpu::CpuDevice cpu(0);
  Scene scene;
  const device::ChangeSet changes = scene.Changes();
  const auto cpu_committed = cpu.Commit(changes);
  ASSERT_TRUE(cpu_committed.has_value()) << cpu_committed.error().message();
  const auto gpu_committed = gpu->Commit(changes);
  ASSERT_TRUE(gpu_committed.has_value()) << gpu_committed.error().message();

  const Buffers expected = Render(cpu);
  const Buffers actual = Render(*gpu);

  using integrator::testing::FilmsAgree;
  EXPECT_TRUE(FilmsAgree(expected.depth, actual.depth, 1, kAgreement));
  EXPECT_TRUE(FilmsAgree(expected.normal, actual.normal, 3, kAgreement));
  EXPECT_TRUE(FilmsAgree(expected.albedo, actual.albedo, 3, kAgreement));
  EXPECT_TRUE(FilmsAgree(PlaceholderColor(expected, 0), actual.color, 3,
                         kColorAgreement));
  // The base colors are those of the materials and lights, not all one. The
  // ground's red covers part of the image.
  EXPECT_NE(std::ranges::min(expected.albedo),
            std::ranges::max(expected.albedo));
  // Most rays hit something, so the comparison is not of two empty images.
  EXPECT_GT(std::ranges::count_if(
                expected.depth, [](float depth) { return !std::isinf(depth); }),
            static_cast<std::ptrdiff_t>(kPixels / 4));
}

// Both devices cast the same camera rays, from the same points of the lens
// at the same times. Through a thin lens and from a moving camera, the GPU's
// depth and albedos match the CPU's within kAgreement. The test renders the
// first frame of a run and a later one. The later frame's rays differ, so
// its depth differs from the first frame's.
TEST(GpuRenderTest, CastsTheCameraRaysOfTheCpuDevice) {
  auto module = Module::Load(UMBRA_GPU_MODULE_PATH);
  ASSERT_TRUE(module.has_value()) << module.error().message();
  const std::unique_ptr<device::Device> gpu = UsableGpu(*module);
  if (gpu == nullptr) {
    GTEST_SKIP() << "no usable GPU";
  }
  const auto embree = ext::embree::Initialize();
  ASSERT_TRUE(embree.has_value()) << embree.error().message();
  device::cpu::CpuDevice cpu(0);
  Scene scene;
  const device::ChangeSet changes = scene.LensChanges();
  const auto cpu_committed = cpu.Commit(changes);
  ASSERT_TRUE(cpu_committed.has_value()) << cpu_committed.error().message();
  const auto gpu_committed = gpu->Commit(changes);
  ASSERT_TRUE(gpu_committed.has_value()) << gpu_committed.error().message();
  using integrator::testing::FilmsAgree;
  std::vector<std::vector<float>> depths;
  for (const std::uint32_t number : {0U, 5U}) {
    const Buffers expected = Render(cpu, number);
    const Buffers actual = Render(*gpu, number);
    EXPECT_TRUE(FilmsAgree(expected.depth, actual.depth, 1, kAgreement))
        << "frame " << number;
    EXPECT_TRUE(FilmsAgree(expected.albedo, actual.albedo, 3, kAgreement))
        << "frame " << number;
    // The image is not empty. The depth varies over it, as the scene does.
    EXPECT_NE(std::ranges::min(expected.depth),
              std::ranges::max(expected.depth));
    depths.push_back(actual.depth);
  }
  EXPECT_FALSE(FilmsAgree(depths.front(), depths.back(), 1, kAgreement));
}

}  // namespace
}  // namespace umbra::device::gpu
