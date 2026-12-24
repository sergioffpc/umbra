// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks that a GPU device, loaded through the GPU module, renders the light of
// the CPU device.
//
// Why the two are compared. No one can say in advance what each pixel of a
// scene should be. But the two devices trace rays with two libraries that share
// no code: Embree on the CPU (src/device/cpu/trace.h), and OptiX on the GPU
// (src/device/gpu/backend/pipeline.h). If both give the same image, each has
// built its BVHs right. Each has also carried rays through instance transforms,
// blended motion at each ray's time, and turned normals to world space right.
// An error in either would show as a region of pixels that differ.
//
// How close they must be. The rest of a path's math is single-source, and both
// devices draw each sample from the same sampler. So each sample's camera ray
// and path are the same on both, until a ray grazes an edge, where rounding
// decides what it meets. The depth, the geometric normal and the base color, as
// the albedo, agree in every pixel but a few on edges. The color, the light
// that each path carries, agrees in most pixels to rounding, and over the image
// within noise. The comparisons are the integrator's tests of two device films
// (tests/render/backend/integrator/device_agreement.h).
//
// The renders:
//
// 1. A scene with every kind of geometry that a device traces:
//    - instancing;
//    - instances that move within the shutter;
//    - points that deform within the shutter;
//    - sphere and rect lights placed with a rotation.
//    Its base colors cover a material per prototype, a material per triangle, a
//    prototype with none, and the lights' own colors. Each device looks them up
//    through tables of its own.
// 2. A scene with every kind of light that a path samples: a sphere, a rect, a
//    disk, a cylinder, a point, a spot, a distant light with an angle, one
//    without, and a dome. Each device joins the lights' emitters into one
//    table, and chooses among them by their power.
// 3. A product with more pixels than a GPU's paths. The GPU renders it in
//    waves, which split each pass (src/device/gpu/backend/paths.h).
// 4. A view through a thin lens, from a camera that moves within the shutter.
//    It compares the single-source camera rays
//    (include/umbra/render/backend/camera/camera_rays.h) as each compiler
//    builds them. The lens samples and the shutter's time take the branches of
//    GenerateRay that a still pinhole leaves out. The depth of every pixel
//    depends on where its rays leave the lens, and when.
// 5. A render that counts the rays of each kind that each device traces.
//
// Two more tests look at the GPU's memory: a second render allocates nothing,
// and the bytes held by kind sum to all the bytes held.

#include "umbra/device/gpu/module.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <numbers>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "device_agreement.h"
#include "umbra/base/bridge/embree/embree.h"
#include "umbra/base/colorimetry/color.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/ray_counts.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/image.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/gpu/module_abi.h"
#include "umbra/device/pipeline/device.h"

namespace umbra::device::gpu {
namespace {

// A length of a camera or a light, as render data holds it.
using Meters = base::quantity::Meters<double>;

using contract::prim::Float3;
using contract::prim::Triangle;

// A translation by (x, y, z), from `Space` to the world, for row vectors.
template <typename Space>
base::math::Transformd<Space, base::math::World> Translation(double x_offset,
                                                             double y_offset,
                                                             double z_offset) {
  const std::array<double, 16> numbers{
      1.0,      0.0,      0.0,      0.0,  //
      0.0,      1.0,      0.0,      0.0,  //
      0.0,      0.0,      1.0,      0.0,  //
      x_offset, y_offset, z_offset, 1.0,
  };
  return base::math::Transformd<Space, base::math::World>::FromRows(numbers);
}

// A rotation by `angle` radians about X, then a translation, from a light's
// space to the world, for row vectors.
base::math::Transformd<base::math::Light, base::math::World> RotationX(
    double angle, double x_offset, double y_offset, double z_offset) {
  const double cosine = std::cos(angle);
  const double sine = std::sin(angle);
  const std::array<double, 16> numbers{
      1.0,      0.0,      0.0,      0.0,  //
      0.0,      cosine,   sine,     0.0,  //
      0.0,      -sine,    cosine,   0.0,  //
      x_offset, y_offset, z_offset, 1.0,
  };
  return base::math::Transformd<base::math::Light, base::math::World>::FromRows(
      numbers);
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
    point.value = point.value +
                  base::math::Vectorf<base::math::Object>(0.0F, height, 0.0F);
  }
  return points;
}
// The deforming cube's points at the shutter's close, 0.3 meters up.
constexpr std::array<Float3, 8> kRaisedPoints = Raised(0.3F);

// The materials of the scene: a red UsdPreviewSurface, and a standard
// surface of blue base color at half its weight.
const std::array kRedParameters = {
    contract::prim::Parameter{
        .name = "diffuseColor",
        .value = base::colorimetry::Color{.rgb = {0.63F, 0.065F, 0.05F}},
    },
};
const std::array kBlueParameters = {
    contract::prim::Parameter{
        .name = "base_color",
        .value = base::colorimetry::Color{.rgb = {0.1F, 0.2F, 0.9F}},
    },
    contract::prim::Parameter{.name = "base", .value = 0.5F},
};
const std::array kRedNodes = {
    contract::prim::MaterialNode{
        .name = "surface",
        .kind = contract::prim::ShaderKind::kMaterialX,
        .shader = "ND_UsdPreviewSurface_surfaceshader",
        .parameters = kRedParameters,
        .connections = {},
    },
};
const std::array kBlueNodes = {
    contract::prim::MaterialNode{
        .name = "surface",
        .kind = contract::prim::ShaderKind::kMaterialX,
        .shader = "ND_standard_surface_surfaceshader",
        .parameters = kBlueParameters,
        .connections = {},
    },
};
const std::array kMaterials = {
    contract::prim::MaterialNetwork{
        .id = contract::prim::MaterialId{0},
        .path = "/Looks/Red",
        .nodes = kRedNodes,
        .surface = {.node = contract::prim::NodeIndex(0), .name = "out"},
    },
    contract::prim::MaterialNetwork{
        .id = contract::prim::MaterialId{1},
        .path = "/Looks/Blue",
        .nodes = kBlueNodes,
        .surface = {.node = contract::prim::NodeIndex(0), .name = "out"},
    },
};
// The ground is red. The cube's faces alternate red and blue, by the
// material of each triangle. The deforming cube has no material.
constexpr std::array kGroundMaterials = {contract::prim::MaterialId{0}};
constexpr std::array kCubeMaterials = {
    contract::prim::MaterialId{0},
    contract::prim::MaterialId{1},
};
constexpr std::array<std::uint32_t, 12> kCubeTriangleMaterials = {
    0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1,
};

// The colors of the lights of Scene, the sphere's and the rect's.
constexpr base::colorimetry::Color kSphereColor{.rgb = {1.0F, 0.9F, 0.7F}};
constexpr base::colorimetry::Color kRectColor{.rgb = {0.6F, 0.8F, 1.0F}};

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
    still_ = {Translation<base::math::Object>(1.0, 0.5, 1.0)};
    other_ = {Translation<base::math::Object>(2.5, 0.5, -1.0)};
    moving_ = {
        Translation<base::math::Object>(-2.0, 0.5, 0.0),
        Translation<base::math::Object>(-1.0, 0.8, 0.0),
    };
    origin_ = {Translation<base::math::Object>(0.0, 0.0, 0.0)};
    deforming_at_ = {Translation<base::math::Object>(0.0, 0.5, -2.0)};
    sphere_at_ = {Translation<base::math::Light>(0.0, 3.0, 0.0)};
    rect_at_ = {RotationX(-0.5, 3.0, 2.5, -2.0)};
    camera_at_ = {Translation<base::math::Camera>(0.0, 1.0, 8.0)};
    moving_camera_at_ = {
        Translation<base::math::Camera>(0.0, 1.0, 8.0),
        Translation<base::math::Camera>(0.4, 1.2, 8.0),
    };
    cube_instances_ = {
        contract::prim::Instance{.to_world = still_, .primvars = {}},
        contract::prim::Instance{.to_world = other_, .primvars = {}},
        contract::prim::Instance{.to_world = moving_, .primvars = {}},
    };
    ground_instances_ = {
        contract::prim::Instance{.to_world = origin_, .primvars = {}},
    };
    deforming_instances_ = {
        contract::prim::Instance{.to_world = deforming_at_, .primvars = {}},
    };
    sphere_instances_ = {
        contract::prim::LightInstance{.to_world = sphere_at_, .primvars = {}},
    };
    rect_instances_ = {
        contract::prim::LightInstance{.to_world = rect_at_, .primvars = {}},
    };
    PlaceOtherLights();
    cube_keys_ = {kCubePoints};
    ground_keys_ = {kGroundPoints};
    deforming_keys_ = {kCubePoints, kRaisedPoints};
  }

  // The change set that adds the whole scene. Its views point into this
  // Scene, which must outlive it.
  [[nodiscard]] contract::prim::ChangeSet Changes() {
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
        Light(0, "/sphere",
              contract::prim::Light::Sphere{.radius = Meters(0.4)},
              sphere_instances_),
        Light(1, "/rect",
              contract::prim::Light::Rect{
                  .width = Meters(2.0),
                  .height = Meters(1.0),
                  .texture = {},
              },
              rect_instances_),
    };
    lights_.at(0).color = kSphereColor;
    lights_.at(1).color = kRectColor;
    contract::prim::Camera camera;
    camera.path = "/camera";
    camera.camera_to_world = camera_at_;
    camera.focal_length = Meters(35.0);
    camera.aperture = {Meters(36.0), Meters(24.0)};
    camera.clipping_range = {Meters(0.1), Meters(1000.0)};
    cameras_ = {camera};
    contract::prim::ChangeSet changes;
    changes.ids.prototypes =
        contract::prim::IdCount<contract::prim::PrototypeId>(3);
    changes.ids.lights = contract::prim::IdCount<contract::prim::LightId>(2);
    changes.ids.materials =
        contract::prim::IdCount<contract::prim::MaterialId>(2);
    changes.ids.cameras = contract::prim::IdCount<contract::prim::CameraId>(1);
    changes.prototypes.added = prototypes_;
    changes.lights.added = lights_;
    changes.materials.added = kMaterials;
    changes.cameras.added = cameras_;
    return changes;
  }
  // The change set of Changes, lit instead by every kind of light that a
  // path samples. Each light has a color of its own.
  [[nodiscard]] contract::prim::ChangeSet AllLightsChanges() {
    contract::prim::ChangeSet changes = Changes();
    lights_.clear();
    // Reserved, so that no light moves as the next is added.
    lights_.reserve(kAllLights);
    AddShapedLights();
    AddOtherLights();
    changes.ids.lights = contract::prim::IdCount<contract::prim::LightId>(
        static_cast<std::uint32_t>(lights_.size()));
    changes.lights.added = lights_;
    return changes;
  }
  // The change set of Changes, seen instead by a 35 mm camera at f/1. Its
  // lens is 1.75 cm in radius, focused on the still cube 7 m away. The
  // camera moves 0.4 m right and 0.2 m up within the shutter.
  [[nodiscard]] contract::prim::ChangeSet LensChanges() {
    contract::prim::ChangeSet changes = Changes();
    contract::prim::Camera& camera = cameras_.front();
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
  static contract::prim::Prototype Prototype(
      std::uint32_t number, std::string_view path,
      std::span<const std::span<const Float3>> points,
      std::span<const Triangle> triangles,
      std::span<const contract::prim::Instance> instances) {
    contract::prim::Prototype prototype;
    prototype.id = contract::prim::PrototypeId{number};
    prototype.path = path;
    prototype.points = points;
    prototype.triangles = triangles;
    prototype.instances = instances;
    return prototype;
  }

  // The count of lights of AllLightsChanges.
  static constexpr std::size_t kAllLights = 9;

  // The instance of a light placed by `to_world`.
  static std::vector<contract::prim::LightInstance> InstanceAt(
      std::span<
          const base::math::Transformd<base::math::Light, base::math::World>>
          to_world) {
    return {
        contract::prim::LightInstance{.to_world = to_world, .primvars = {}}};
  }

  // Places the lights that only AllLightsChanges adds. A light faces along
  // its −Z axis, so a turn by −π/2 about X turns it down, toward −Y.
  void PlaceOtherLights() {
    down_at_ = {RotationX(-std::numbers::pi / 2, -3.0, 2.0, 1.0)};
    side_at_ = {Translation<base::math::Light>(-1.5, 1.5, 2.0)};
    point_at_ = {Translation<base::math::Light>(1.5, 1.2, 2.5)};
    spot_at_ = {RotationX(-std::numbers::pi / 2, 0.0, 2.5, -1.0)};
    slanted_at_ = {RotationX(-1.0, 0.0, 0.0, 0.0)};
    sun_at_ = {RotationX(-1.2, 0.0, 0.0, 0.0)};
    sky_at_ = {Translation<base::math::Light>(0.0, 0.0, 0.0)};
    down_instances_ = InstanceAt(down_at_);
    side_instances_ = InstanceAt(side_at_);
    point_instances_ = InstanceAt(point_at_);
    spot_instances_ = InstanceAt(spot_at_);
    slanted_instances_ = InstanceAt(slanted_at_);
    sun_instances_ = InstanceAt(sun_at_);
    sky_instances_ = InstanceAt(sky_at_);
  }

  // Adds a light of `shape` at `path`, of `color`, placed by `at`, to
  // `lights_`.
  contract::prim::Light& AddLight(
      std::string_view path, const contract::prim::Light::Shape& shape,
      std::span<const contract::prim::LightInstance> at,
      const base::colorimetry::Color& color) {
    contract::prim::Light light =
        Light(static_cast<std::uint32_t>(lights_.size()), path, shape, at);
    light.color = color;
    lights_.push_back(light);
    return lights_.back();
  }

  // Adds the lights of AllLightsChanges that have an area: a sphere, a rect,
  // a disk and a cylinder.
  void AddShapedLights() {
    AddLight("/sphere", contract::prim::Light::Sphere{.radius = Meters(0.4)},
             sphere_instances_, kSphereColor);
    AddLight("/rect",
             contract::prim::Light::Rect{
                 .width = Meters(2.0),
                 .height = Meters(1.0),
                 .texture = {},
             },
             rect_instances_, kRectColor);
    AddLight("/disk", contract::prim::Light::Disk{.radius = Meters(0.5)},
             down_instances_, {.rgb = {0.9F, 0.5F, 0.3F}});
    AddLight("/cylinder",
             contract::prim::Light::Cylinder{.length = Meters(1.0),
                                             .radius = Meters(0.1)},
             side_instances_, {.rgb = {0.3F, 0.9F, 0.4F}});
  }

  // Adds the lights of AllLightsChanges that have no area, or lie infinitely
  // far: a point, a spot, a distant light with and without an angle, and a
  // dome.
  void AddOtherLights() {
    AddLight("/point",
             contract::prim::Light::Sphere{
                 .radius = Meters(0.1),
                 .kind = contract::prim::SphereKind::kPoint,
             },
             point_instances_, {.rgb = {1.0F, 1.0F, 1.0F}});
    AddLight("/spot", contract::prim::Light::Sphere{.radius = Meters(0.05)},
             spot_instances_, {.rgb = {1.0F, 0.8F, 0.6F}})
        .cone_angle = base::quantity::Radians<float>(0.6F);
    AddLight("/distant", contract::prim::Light::Distant{}, slanted_instances_,
             {.rgb = {0.2F, 0.2F, 0.25F}});
    AddLight("/sun",
             contract::prim::Light::Distant{
                 .angular_diameter = base::quantity::Radians<double>(0.1)},
             sun_instances_, {.rgb = {0.5F, 0.45F, 0.4F}});
    AddLight("/sky", contract::prim::Light::Dome{}, sky_instances_,
             {.rgb = {0.05F, 0.07F, 0.1F}});
  }

  // Light `number` at `path`, of `shape`, with its instances.
  static contract::prim::Light Light(
      std::uint32_t number, std::string_view path,
      const contract::prim::Light::Shape& shape,
      std::span<const contract::prim::LightInstance> instances) {
    contract::prim::Light light;
    light.id = contract::prim::LightId{number};
    light.path = path;
    light.shape = shape;
    light.instances = instances;
    return light;
  }

  // The transforms of each prototype's instance, one per motion sample.
  // `moving_` has two, so its instance moves within the shutter.
  std::vector<base::math::Transformd<base::math::Object, base::math::World>>
      still_, other_, moving_, origin_, deforming_at_;
  // The transforms of each light's instance.
  std::vector<base::math::Transformd<base::math::Light, base::math::World>>
      sphere_at_, rect_at_, down_at_, side_at_, point_at_, spot_at_,
      slanted_at_, sun_at_, sky_at_;
  // The camera's still transform, and the transforms of the camera of
  // LensChanges, one per motion sample.
  std::vector<base::math::Transformd<base::math::Camera, base::math::World>>
      camera_at_, moving_camera_at_;
  // The instances of each prototype.
  std::vector<contract::prim::Instance> cube_instances_, ground_instances_,
      deforming_instances_;
  // The instances of each light.
  std::vector<contract::prim::LightInstance> sphere_instances_, rect_instances_,
      down_instances_, side_instances_, point_instances_, spot_instances_,
      slanted_instances_, sun_instances_, sky_instances_;
  // The points of each prototype, one span per motion sample. The deforming
  // cube has two.
  std::vector<std::span<const Float3>> cube_keys_, ground_keys_,
      deforming_keys_;
  // The prims the change set adds, kept for its views.
  std::vector<contract::prim::Prototype> prototypes_;
  std::vector<contract::prim::Light> lights_;
  std::vector<contract::prim::Camera> cameras_;
};

// The image: 200 × 130 pixels. Neither side is a power of two, so the test
// also compares how the devices index a data window whose rows are not
// aligned.
constexpr std::array<std::int32_t, 2> kResolution = {200, 130};
// The pixels of the image.
constexpr std::size_t kPixels =
    static_cast<std::size_t>(kResolution.at(0)) * kResolution.at(1);

// What a render renders: its image's resolution, in pixels, and its samples per
// pixel.
struct Product {
  std::array<std::int32_t, 2> resolution = kResolution;
  std::uint32_t samples = kSamples;
  // The frame's number in the run.
  std::uint32_t number = 0;

  // The pixels of the image.
  [[nodiscard]] std::size_t pixels() const {
    return static_cast<std::size_t>(resolution.at(0)) *
           static_cast<std::size_t>(resolution.at(1));
  }
};

// The render buffers of a render:
// - the depth in meters, +∞ on a miss;
// - the normal in world space;
// - the base color as the albedo;
// - the color, the light that the paths carry.
struct Buffers {
  explicit Buffers(std::size_t pixels)
      : depth(pixels),
        normal(3 * pixels),
        color(3 * pixels),
        albedo(3 * pixels) {}

  std::vector<float> depth;
  std::vector<float> normal;
  std::vector<float> color;
  std::vector<float> albedo;
};

// Renders the scene committed to `device` into new buffers. The device alone
// takes every pass of `product`, over a shutter from −0.25 to 0.25. Its
// device film merges into the buffers as the render pass merges it. The
// device counts its batches into `log`.
Buffers Render(pipeline::Device& device, const Product& product,
               contract::pass::BatchLog& log) {
  Buffers buffers(product.pixels());
  const std::array vars = {
      contract::product::FilmVar{
          .source = contract::product::VarSource::kDepth,
          .pixels = buffers.depth,
          .channels = base::quantity::ChannelCount(1),
      },
      contract::product::FilmVar{
          .source = contract::product::VarSource::kNormal,
          .pixels = buffers.normal,
          .channels = base::quantity::ChannelCount(3),
      },
      contract::product::FilmVar{
          .source = contract::product::VarSource::kColor,
          .pixels = buffers.color,
          .channels = base::quantity::ChannelCount(3),
      },
      contract::product::FilmVar{
          .source = contract::product::VarSource::kAlbedo,
          .pixels = buffers.albedo,
          .channels = base::quantity::ChannelCount(3),
      },
  };
  const contract::product::FrameParameters frame{
      .number = base::quantity::FrameIndex(product.number),
      .shutter =
          {
              .open = base::quantity::FrameOffset(-0.25),
              .close = base::quantity::FrameOffset(0.25),
          },
      .camera = contract::prim::CameraId{0},
      .image =
          {
              .resolution = product.resolution,
              .window =
                  {
                      .first = {},
                      .end = {product.resolution.at(0),
                              product.resolution.at(1)},
                  },
          },
      .samples_per_pixel = base::quantity::SampleCount(product.samples),
      .vars = vars,
  };
  contract::pass::PassCounter passes(frame.samples_per_pixel);
  std::array<contract::film::HostFilm, 1> films;
  const auto rendered = device.Render(frame, passes, films.front(), log);
  EXPECT_TRUE(rendered.has_value()) << rendered.error().message();
  EXPECT_EQ(passes.taken(), passes.count());
  const auto layout = contract::film::PlanFilm(frame);
  EXPECT_TRUE(layout.has_value());
  std::vector<float> counts(layout.has_value() ? layout->pixels.Value() : 0,
                            0.0F);
  EXPECT_EQ(contract::film::TakeFilms(
                films, layout.value_or(contract::film::FilmLayout()),
                {.counts = counts, .vars = vars}),
            passes.count());
  return buffers;
}

// Render, with a log that only counts.
Buffers Render(pipeline::Device& device, const Product& product = {}) {
  contract::pass::BatchLog unrecorded;
  return Render(device, product, unrecorded);
}

// The device on the first GPU that the module describes. None when the GPU
// is not usable, or the device cannot be made.
std::unique_ptr<pipeline::Device> UsableGpu(const Module& module) {
  const auto gpus = module.DescribeDevices();
  if (!gpus.has_value() || gpus->gpus.empty() ||
      gpus->gpus.front().usability != GpuUsability::kUsable) {
    return nullptr;
  }
  auto created = module.CreateDevice(gpus->gpus.front().ordinal);
  return created.has_value() ? *std::move(created) : nullptr;
}

// How closely the light of the device films must agree: to rounding in
// most pixels, and within noise over the image.
const render::backend::integrator::testing::LightAgreement kLightAgreement =
    render::backend::integrator::testing::PathAgreement(kPixels);

// The share of a kind of rays by which the devices' counts may differ. A
// path that a grazing ray sends elsewhere on one device bounces a different
// number of times.
constexpr base::quantity::Fraction kRayAgreement(0.002F);

// How closely the device films must agree: to rounding, but for the edge
// pixels.
constexpr render::backend::integrator::testing::Agreement kAgreement =
    render::backend::integrator::testing::EdgeAgreement(kPixels);

// Commits `changes` to a CPU device and to `gpu`, and renders `product` on
// both. Gives the CPU's buffers, then the GPU's.
std::pair<Buffers, Buffers> RenderOnBoth(
    const contract::prim::ChangeSet& changes, pipeline::Device& gpu,
    const Product& product = {}) {
  const auto embree = base::bridge::embree::Initialize();
  EXPECT_TRUE(embree.has_value()) << embree.error().message();
  cpu::CpuDevice cpu(base::identity::NumaNode{0});
  const auto cpu_committed = cpu.Commit(changes);
  EXPECT_TRUE(cpu_committed.has_value()) << cpu_committed.error().message();
  const auto gpu_committed = gpu.Commit(changes);
  EXPECT_TRUE(gpu_committed.has_value()) << gpu_committed.error().message();
  Buffers expected = Render(cpu, product);
  return {std::move(expected), Render(gpu, product)};
}

// The GPU traces the first hits that the CPU traces, and the light of its
// paths. Its depth, normals and albedos match the CPU's within kAgreement,
// and its colors within kLightAgreement. The image is one where most rays
// hit.
TEST(GpuRenderTest, RendersTheLightOfTheCpuDevice) {
  auto module = Module::Load(UMBRA_GPU_MODULE_PATH);
  ASSERT_TRUE(module.has_value()) << module.error().message();
  const std::unique_ptr<pipeline::Device> gpu = UsableGpu(*module);
  if (gpu == nullptr) {
    GTEST_SKIP() << "no usable GPU";
  }
  Scene scene;
  const auto [expected, actual] = RenderOnBoth(scene.Changes(), *gpu);

  using render::backend::integrator::testing::FilmsAgree;
  using render::backend::integrator::testing::LightAgrees;
  EXPECT_TRUE(FilmsAgree(expected.depth, actual.depth, 1, kAgreement));
  EXPECT_TRUE(FilmsAgree(expected.normal, actual.normal, 3, kAgreement));
  EXPECT_TRUE(FilmsAgree(expected.albedo, actual.albedo, 3, kAgreement));
  EXPECT_TRUE(LightAgrees(expected.color, actual.color, 3, kLightAgreement));
  // The scene is lit: the light is not black.
  EXPECT_GT(std::ranges::max(expected.color), 0.0F);
  // The base colors are those of the materials and lights, not all one. The
  // ground's red covers part of the image.
  EXPECT_NE(std::ranges::min(expected.albedo),
            std::ranges::max(expected.albedo));
  // Most rays hit something, so the comparison is not of two empty images.
  EXPECT_GT(std::ranges::count_if(
                expected.depth, [](float depth) { return !std::isinf(depth); }),
            static_cast<std::ptrdiff_t>(kPixels / 4));
}

// Every kind of light that a path samples lights the GPU's paths as it
// lights the CPU's. Their colors match within kLightAgreement.
TEST(GpuRenderTest, SamplesEveryKindOfLightAsTheCpuDevice) {
  auto module = Module::Load(UMBRA_GPU_MODULE_PATH);
  ASSERT_TRUE(module.has_value()) << module.error().message();
  const std::unique_ptr<pipeline::Device> gpu = UsableGpu(*module);
  if (gpu == nullptr) {
    GTEST_SKIP() << "no usable GPU";
  }
  Scene scene;
  const auto [expected, actual] = RenderOnBoth(scene.AllLightsChanges(), *gpu);
  EXPECT_TRUE(render::backend::integrator::testing::LightAgrees(
      expected.color, actual.color, 3, kLightAgreement));
  // The scene is lit: the light is not black.
  EXPECT_GT(std::ranges::max(expected.color), 0.0F);
}

// A product of more pixels than a GPU's paths renders in waves. A pass
// splits over two waves. The GPU's light matches the CPU's within the
// agreement of the product's pixels.
TEST(GpuRenderTest, RendersAProductLargerThanItsPaths) {
  auto module = Module::Load(UMBRA_GPU_MODULE_PATH);
  ASSERT_TRUE(module.has_value()) << module.error().message();
  const std::unique_ptr<pipeline::Device> gpu = UsableGpu(*module);
  if (gpu == nullptr) {
    GTEST_SKIP() << "no usable GPU";
  }
  // 1100 × 960 pixels, more than the 2²⁰ paths a GPU holds.
  const Product large{.resolution = {1100, 960}, .samples = 2, .number = 0};
  Scene scene;
  const auto [expected, actual] = RenderOnBoth(scene.Changes(), *gpu, large);
  using render::backend::integrator::testing::FilmsAgree;
  EXPECT_TRUE(FilmsAgree(
      expected.depth, actual.depth, 1,
      render::backend::integrator::testing::EdgeAgreement(large.pixels())));
  EXPECT_TRUE(render::backend::integrator::testing::LightAgrees(
      expected.color, actual.color, 3,
      render::backend::integrator::testing::PathAgreement(large.pixels())));
}

// The bytes that `device` holds after a commit of no change to `scene`.
base::quantity::Bytes HeldBytes(pipeline::Device& device,
                                const contract::prim::ChangeSet& scene) {
  contract::prim::ChangeSet unchanged;
  unchanged.ids = scene.ids;
  const auto committed = device.Commit(unchanged);
  EXPECT_TRUE(committed.has_value()) << committed.error().message();
  return device.last_commit().held_bytes;
}

// A GPU's paths take the same memory whatever the product, and a render
// allocates nothing once a product has rendered. A product renders twice,
// and the device holds the same bytes after each. A larger product grows
// only the device film, by the bytes of its pixels.
TEST(GpuRenderTest, HoldsTheSameMemoryForProductsOfAnySize) {
  auto module = Module::Load(UMBRA_GPU_MODULE_PATH);
  ASSERT_TRUE(module.has_value()) << module.error().message();
  const std::unique_ptr<pipeline::Device> gpu = UsableGpu(*module);
  if (gpu == nullptr) {
    GTEST_SKIP() << "no usable GPU";
  }
  Scene scene;
  const contract::prim::ChangeSet changes = scene.Changes();
  const auto committed = gpu->Commit(changes);
  ASSERT_TRUE(committed.has_value()) << committed.error().message();
  const Product large{.resolution = {1100, 960}, .samples = 2, .number = 0};
  Render(*gpu);
  const base::quantity::Bytes small_held = HeldBytes(*gpu, changes);
  Render(*gpu);
  EXPECT_EQ(HeldBytes(*gpu, changes), small_held);
  Render(*gpu, large);
  const base::quantity::Bytes large_held = HeldBytes(*gpu, changes);
  Render(*gpu, large);
  EXPECT_EQ(HeldBytes(*gpu, changes), large_held);
  // The film's planes: the count, the depth, and three channels each of
  // the normal, the color and the albedo.
  constexpr std::size_t kFilmFloats = 11;
  EXPECT_EQ(
      large_held - small_held,
      base::quantity::BytesOf<float>(kFilmFloats * (large.pixels() - kPixels)));
}

// A GPU's kinds sum to its held bytes, so no buffer it holds goes unnamed.
// Once a product has rendered, the GPU holds a film and paths too. A commit
// of no change then counts them with the scene's points, indices and
// structures.
TEST(GpuRenderTest, CountsEveryByteHeldUnderAKind) {
  auto module = Module::Load(UMBRA_GPU_MODULE_PATH);
  ASSERT_TRUE(module.has_value()) << module.error().message();
  const std::unique_ptr<pipeline::Device> gpu = UsableGpu(*module);
  if (gpu == nullptr) {
    GTEST_SKIP() << "no usable GPU";
  }
  Scene scene;
  const contract::prim::ChangeSet changes = scene.Changes();
  const auto committed = gpu->Commit(changes);
  ASSERT_TRUE(committed.has_value()) << committed.error().message();
  Render(*gpu);
  const base::quantity::Bytes held = HeldBytes(*gpu, changes);

  const contract::metric::HeldByKind& kinds = gpu->last_commit().held_by_kind;
  EXPECT_GT(held, base::quantity::Bytes());
  EXPECT_EQ(kinds.total(), held);
  using enum contract::metric::MemoryKind;
  for (const contract::metric::MemoryKind kind :
       {kPoints, kIndices, kStructures, kFilms, kPaths}) {
    EXPECT_GT(kinds.at(kind), base::quantity::Bytes())
        << contract::metric::kMemoryKindNames.at(std::to_underlying(kind));
  }
  EXPECT_EQ(kinds.at(kTextures), base::quantity::Bytes());
}

// Both devices cast the same camera rays, from the same points of the lens
// at the same times. Through a thin lens and from a moving camera, the GPU's
// depth and albedos match the CPU's within kAgreement. The test renders the
// first frame of a run and a later one. The later frame's rays differ, so
// its depth differs from the first frame's.
TEST(GpuRenderTest, CastsTheCameraRaysOfTheCpuDevice) {
  auto module = Module::Load(UMBRA_GPU_MODULE_PATH);
  ASSERT_TRUE(module.has_value()) << module.error().message();
  const std::unique_ptr<pipeline::Device> gpu = UsableGpu(*module);
  if (gpu == nullptr) {
    GTEST_SKIP() << "no usable GPU";
  }
  const auto embree = base::bridge::embree::Initialize();
  ASSERT_TRUE(embree.has_value()) << embree.error().message();
  cpu::CpuDevice cpu(base::identity::NumaNode{0});
  Scene scene;
  const contract::prim::ChangeSet changes = scene.LensChanges();
  const auto cpu_committed = cpu.Commit(changes);
  ASSERT_TRUE(cpu_committed.has_value()) << cpu_committed.error().message();
  const auto gpu_committed = gpu->Commit(changes);
  ASSERT_TRUE(gpu_committed.has_value()) << gpu_committed.error().message();
  using render::backend::integrator::testing::FilmsAgree;
  std::vector<std::vector<float>> depths;
  for (const std::uint32_t number : {0U, 5U}) {
    const Buffers expected = Render(cpu, {.number = number});
    const Buffers actual = Render(*gpu, {.number = number});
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

// The GPU counts the rays of its paths as the CPU counts them. Both cast a
// camera ray per sample. Their paths bounce and sample lights alike, but for
// a ray that grazes an edge. So the bounce rays and the shadow rays agree
// within kRayAgreement. The scene holds every kind of light, so its paths
// cast shadow rays to each.
TEST(GpuRenderTest, CountsTheRaysOfTheCpuDevice) {
  auto module = Module::Load(UMBRA_GPU_MODULE_PATH);
  ASSERT_TRUE(module.has_value()) << module.error().message();
  const std::unique_ptr<pipeline::Device> gpu = UsableGpu(*module);
  if (gpu == nullptr) {
    GTEST_SKIP() << "no usable GPU";
  }
  const auto embree = base::bridge::embree::Initialize();
  ASSERT_TRUE(embree.has_value()) << embree.error().message();
  cpu::CpuDevice cpu(base::identity::NumaNode{0});
  Scene scene;
  const contract::prim::ChangeSet changes = scene.AllLightsChanges();
  ASSERT_TRUE(cpu.Commit(changes).has_value());
  ASSERT_TRUE(gpu->Commit(changes).has_value());
  const Product product;
  contract::pass::BatchLog cpu_log;
  contract::pass::BatchLog gpu_log;
  Render(cpu, product, cpu_log);
  Render(*gpu, product, gpu_log);
  const contract::pass::RayCounts& expected = cpu_log.rays();
  const contract::pass::RayCounts& actual = gpu_log.rays();
  EXPECT_EQ(actual.camera,
            contract::pass::RayCount(product.pixels() * product.samples));
  EXPECT_EQ(actual.camera, expected.camera);
  const auto agree = [](contract::pass::RayCount cpu_rays,
                        contract::pass::RayCount gpu_rays) {
    const auto difference =
        static_cast<double>(std::max(cpu_rays, gpu_rays).Value() -
                            std::min(cpu_rays, gpu_rays).Value());
    return difference <= static_cast<double>(kRayAgreement.Value()) *
                             static_cast<double>(cpu_rays.Value());
  };
  EXPECT_TRUE(agree(expected.bounce, actual.bounce))
      << expected.bounce.Value() << " bounce rays on the CPU, "
      << actual.bounce.Value() << " on the GPU";
  EXPECT_TRUE(agree(expected.shadow, actual.shadow))
      << expected.shadow.Value() << " shadow rays on the CPU, "
      << actual.shadow.Value() << " on the GPU";
  // The paths bounce, and sample lights.
  EXPECT_GT(expected.bounce, contract::pass::RayCount(0));
  EXPECT_GT(expected.shadow, contract::pass::RayCount(0));
}

}  // namespace
}  // namespace umbra::device::gpu
