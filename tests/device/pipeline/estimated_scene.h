// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A small scene whose frame the devices estimate, then commit and render, and
// the check that what a device holds lies within its estimate
// (include/umbra/device/pipeline/memory_estimate.h).
//
// The scene has a prim of every kind, and the cases an estimate has to count:
//
//   prim                    what it is                         it refers to
//   /World/Ground           8,192 triangles, with normals      Ground
//   /World/Rock             1 triangle, 3 instances, 1 moving  Rock
//   /World/Lamp             a sphere light
//   /World/Sky              a dome light                       noise.exr
//   /World/Looks/Ground     a material                         noise.exr
//   /World/Looks/Rock       a material                         noise.exr
//   /World/Camera           the camera, 3 m before the ground
//   /tex/noise.exr          a texture
//
// The ground's arrays are larger than the chunks that a CPU device shares
// among small arrays (src/device/cpu/copies.h), so they get chunks of their
// own. The texture is read by both materials and by the dome.
//
// Three tests use it: those of the list of prims
// (tests/device/pipeline/memory_estimate_test.cc), of the CPU device
// (tests/device/cpu/cpu_estimate_test.cc) and of the GPU device
// (tests/device/gpu/module_test.cc).

#pragma once

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/pipeline/memory_estimate.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::pipeline::testing {

// The scene of the top of this file. Its change set's views point into its
// arrays, so it is neither copied nor moved.
class EstimatedScene {
 public:
  // The triangles of the ground.
  static constexpr std::uint32_t kGroundTriangles = 8192;

  EstimatedScene() {
    MakeGround();
    MakeRock();
    MakeLights();
    MakeMaterials();
    changes_.ids = {
        .prototypes = contract::prim::IdCount<contract::prim::PrototypeId>(2),
        .lights = contract::prim::IdCount<contract::prim::LightId>(2),
        .materials = contract::prim::IdCount<contract::prim::MaterialId>(2),
        .cameras = contract::prim::IdCount<contract::prim::CameraId>(1),
        .textures = contract::prim::IdCount<contract::prim::TextureId>(1),
    };
    changes_.prototypes.added = prototypes_;
    changes_.lights.added = lights_;
    changes_.materials.added = materials_;
    changes_.cameras.added = cameras_;
    changes_.textures.added = textures_;
  }
  EstimatedScene(const EstimatedScene&) = delete;
  EstimatedScene& operator=(const EstimatedScene&) = delete;
  EstimatedScene(EstimatedScene&&) = delete;
  EstimatedScene& operator=(EstimatedScene&&) = delete;
  ~EstimatedScene() = default;

  // The change set that adds the whole scene to a device that holds nothing.
  [[nodiscard]] const contract::prim::ChangeSet& changes() const {
    return changes_;
  }

  // The change set that changes nothing, once the scene is committed. Its
  // commit counts again what a device holds.
  [[nodiscard]] contract::prim::ChangeSet unchanged() const {
    contract::prim::ChangeSet unchanged;
    unchanged.ids = changes_.ids;
    return unchanged;
  }

  // The product rendered: the depth of 32 × 32 pixels, through camera 0, with
  // 2 samples per pixel.
  [[nodiscard]] const contract::product::FrameParameters& frame() const {
    return frame_;
  }

  // The film of `frame`, which a render writes into.
  [[nodiscard]] std::span<float> depth() { return depth_; }

 private:
  // A transform that moves by `x` meters along x.
  template <typename Space>
  static base::math::Transformd<Space, base::math::World> Moved(double x) {
    return base::math::Transformd<Space, base::math::World>::Translation(x, 0.0,
                                                                         0.0);
  }

  void MakeGround() {
    for (std::uint32_t triangle = 0; triangle < kGroundTriangles; ++triangle) {
      const auto x = static_cast<float>(triangle) * 0.001F;
      const auto first = static_cast<std::uint32_t>(ground_points_.size());
      ground_points_.push_back({.value = {x, 0.0F, 0.0F}, .padding = 0.0F});
      ground_points_.push_back(
          {.value = {x + 0.001F, 0.0F, 0.0F}, .padding = 0.0F});
      ground_points_.push_back({.value = {x, 0.001F, 0.0F}, .padding = 0.0F});
      ground_triangles_.push_back({first, first + 1, first + 2});
      ground_faces_.push_back(triangle);
      ground_counts_.push_back(3);
    }
    ground_normals_.assign(ground_points_.size() * 3, 0.0F);
    for (std::size_t point = 0; point < ground_points_.size(); ++point) {
      ground_normals_.at((point * 3) + 2) = 1.0F;
    }
    ground_samples_.at(0) = ground_points_;
    contract::prim::Prototype& ground = prototypes_.at(0);
    ground.id = contract::prim::PrototypeId{0};
    ground.path = "/World/Ground";
    ground.points = ground_samples_;
    ground.triangles = ground_triangles_;
    ground.source_faces = ground_faces_;
    ground.face_vertex_counts = ground_counts_;
    ground.normals = {
        .name = "normals",
        .rate = contract::prim::PrimvarRate::kPerVertex,
        .components = contract::prim::ComponentCount(3),
        .floats = ground_normals_,
        .integers = {},
        .indices = {},
    };
    ground.materials = ground_materials_;
    ground.instances = ground_instances_;
  }

  void MakeRock() {
    contract::prim::Prototype& rock = prototypes_.at(1);
    rock.id = contract::prim::PrototypeId{1};
    rock.path = "/World/Rock";
    rock.points = rock_samples_;
    rock.triangles = rock_triangles_;
    rock.source_faces = rock_faces_;
    rock.face_vertex_counts = rock_counts_;
    rock.materials = rock_materials_;
    rock.instances = rock_instances_;
  }

  void MakeLights() {
    contract::prim::Light& lamp = lights_.at(0);
    lamp.id = contract::prim::LightId{0};
    lamp.path = "/World/Lamp";
    lamp.shape = contract::prim::Light::Sphere{
        .radius = base::quantity::Meters<double>(0.1),
        .kind = contract::prim::SphereKind::kSurface};
    lamp.instances = lamp_instances_;
    contract::prim::Light& sky = lights_.at(1);
    sky.id = contract::prim::LightId{1};
    sky.path = "/World/Sky";
    sky.shape = contract::prim::Light::Dome{
        .texture = contract::prim::TextureId{0},
        .format = contract::prim::DomeTextureFormat::kAutomatic,
        .orientation = {},
        .portals = {},
    };
    sky.instances = sky_instances_;
  }

  void MakeMaterials() {
    for (std::size_t material = 0; material < materials_.size(); ++material) {
      materials_.at(material) = {
          .id =
              contract::prim::MaterialId{static_cast<std::uint32_t>(material)},
          .path = material == 0 ? "/World/Looks/Ground" : "/World/Looks/Rock",
          .nodes = std::span(nodes_).subspan(material, 1),
          .surface = {.node = contract::prim::NodeIndex(0), .name = "surface"},
      };
    }
  }

  std::vector<contract::prim::Float3> ground_points_;
  std::array<std::span<const contract::prim::Float3>, 1> ground_samples_;
  std::vector<contract::prim::Triangle> ground_triangles_;
  std::vector<std::uint32_t> ground_faces_;
  std::vector<std::uint32_t> ground_counts_;
  std::vector<float> ground_normals_;
  std::array<contract::prim::MaterialId, 1> ground_materials_ = {
      contract::prim::MaterialId{0}};
  std::array<base::math::Transformd<base::math::Object, base::math::World>, 1>
      ground_to_world_ = {Moved<base::math::Object>(0.0)};
  std::array<contract::prim::Instance, 1> ground_instances_ = {
      contract::prim::Instance{.to_world = ground_to_world_, .primvars = {}}};

  std::array<contract::prim::Float3, 3> rock_points_ = {
      contract::prim::Float3{.value = {0.0F, 0.0F, 0.1F}, .padding = 0.0F},
      contract::prim::Float3{.value = {0.1F, 0.0F, 0.1F}, .padding = 0.0F},
      contract::prim::Float3{.value = {0.0F, 0.1F, 0.1F}, .padding = 0.0F},
  };
  std::array<std::span<const contract::prim::Float3>, 1> rock_samples_ = {
      rock_points_};
  std::array<contract::prim::Triangle, 1> rock_triangles_ = {
      contract::prim::Triangle{0, 1, 2}};
  std::array<std::uint32_t, 1> rock_faces_{};
  std::array<std::uint32_t, 1> rock_counts_ = {3};
  std::array<contract::prim::MaterialId, 1> rock_materials_ = {
      contract::prim::MaterialId{1}};
  // Two still places, and one that moves over the shutter.
  std::array<base::math::Transformd<base::math::Object, base::math::World>, 4>
      rock_to_world_ = {
          Moved<base::math::Object>(1.0), Moved<base::math::Object>(2.0),
          Moved<base::math::Object>(3.0), Moved<base::math::Object>(3.5)};
  std::array<contract::prim::Instance, 3> rock_instances_ = {
      contract::prim::Instance{
          .to_world = std::span(rock_to_world_).subspan(0, 1), .primvars = {}},
      contract::prim::Instance{
          .to_world = std::span(rock_to_world_).subspan(1, 1), .primvars = {}},
      contract::prim::Instance{
          .to_world = std::span(rock_to_world_).subspan(2, 2), .primvars = {}},
  };
  std::array<contract::prim::Prototype, 2> prototypes_{};

  std::array<base::math::Transformd<base::math::Light, base::math::World>, 1>
      lamp_to_world_ = {Moved<base::math::Light>(0.5)};
  std::array<contract::prim::LightInstance, 1> lamp_instances_ = {
      contract::prim::LightInstance{.to_world = lamp_to_world_,
                                    .primvars = {}}};
  std::array<base::math::Transformd<base::math::Light, base::math::World>, 1>
      sky_to_world_ = {Moved<base::math::Light>(0.0)};
  std::array<contract::prim::LightInstance, 1> sky_instances_ = {
      contract::prim::LightInstance{.to_world = sky_to_world_, .primvars = {}}};
  std::array<contract::prim::Light, 2> lights_{};

  // Each material's one node reads the texture, and has a roughness.
  std::array<contract::prim::Parameter, 2> parameters_ = {
      contract::prim::Parameter{.name = "base_color_texture",
                                .value = contract::prim::TextureId{0}},
      contract::prim::Parameter{.name = "specular_roughness", .value = 0.5F},
  };
  std::array<contract::prim::MaterialNode, 2> nodes_ = {
      contract::prim::MaterialNode{
          .name = "ground_surface",
          .kind = contract::prim::ShaderKind::kMaterialX,
          .shader = "ND_standard_surface_surfaceshader",
          .parameters = parameters_,
          .connections = {}},
      contract::prim::MaterialNode{
          .name = "rock_surface",
          .kind = contract::prim::ShaderKind::kMaterialX,
          .shader = "ND_standard_surface_surfaceshader",
          .parameters = parameters_,
          .connections = {}},
  };
  std::array<contract::prim::MaterialNetwork, 2> materials_{};

  std::array<base::math::Transformd<base::math::Camera, base::math::World>, 1>
      camera_to_world_ = {base::math::Transformd<
          base::math::Camera, base::math::World>::Translation(0.0, 0.0, 3.0)};
  std::array<contract::prim::Camera, 1> cameras_ = {contract::prim::Camera{
      .id = contract::prim::CameraId{0},
      .path = "/World/Camera",
      .projection = contract::prim::Projection::kPerspective,
      .camera_to_world = camera_to_world_,
      .focal_length = base::quantity::Meters<double>(0.035),
      .aperture = {base::quantity::Meters<double>(0.036),
                   base::quantity::Meters<double>(0.024)},
      .aperture_offset = {},
      .clipping_range = {base::quantity::Meters<double>(0.01),
                         base::quantity::Meters<double>(100.0)},
      .f_stop = 0.0,
      .focus_distance = base::quantity::Meters<double>(3.0),
      .exposure_scale = 1.0F,
  }};

  std::array<contract::prim::Texture, 1> textures_ = {contract::prim::Texture{
      .id = contract::prim::TextureId{0},
      .file = "/tex/noise.exr",
      .color_space = "Raw",
  }};

  contract::prim::ChangeSet changes_;

  std::vector<float> depth_ = std::vector<float>(std::size_t{32} * 32);
  std::array<contract::product::FilmVar, 1> vars_ = {
      contract::product::FilmVar{.source = contract::product::VarSource::kDepth,
                                 .pixels = depth_,
                                 .channels = base::quantity::ChannelCount(1)}};
  contract::product::FrameParameters frame_{
      .shutter = {},
      .camera = contract::prim::CameraId{0},
      .image = {.resolution = {32, 32},
                .window = {.first = {0, 0}, .end = {32, 32}}},
      .samples_per_pixel = base::quantity::SampleCount(2),
      .vars = vars_,
  };
};

// Checks that each kind of `held` lies within the same kind's range of
// `estimate`. Where the range is one number, the kind holds that number.
inline void ExpectHeldWithin(const MemoryEstimate& estimate,
                             const contract::metric::HeldByKind& held) {
  const contract::metric::RangeByKind ranges = estimate.ByKind();
  for (std::size_t kind = 0; kind < contract::metric::kMemoryKinds; ++kind) {
    const contract::metric::ByteRange range = ranges.ranges.at(kind);
    const base::quantity::Bytes bytes = held.bytes.at(kind);
    EXPECT_TRUE(range.Contains(bytes))
        << contract::metric::kMemoryKindNames.at(kind) << ": " << bytes.Value()
        << " bytes held, estimated " << range.minimum.Value() << " to "
        << range.maximum.Value();
  }
}

}  // namespace umbra::device::pipeline::testing

UMBRA_ASSUME_NONNULL_END
