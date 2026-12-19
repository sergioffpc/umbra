// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The change set builder turns host copies into views here. Each member of a
// host copy becomes a span or string_view of the same storage. Each list of
// nested host types becomes an array of views that the builder keeps.
// include/umbra/render/frontend/scene/host_copy.h says what a host copy is, and
// why devices get views of it.
//
// 1. A numeric array or a string becomes a span or string_view of it. That
//    copies nothing, because HostBuffer's storage already has the devices'
//    layout and alignment.
// 2. A list of host types becomes a new std::vector of views. The lists are
//    instances, primvars, nodes, parameters, connections, motion samples of
//    points, and lists of strings. The vector moves into the builder's kept
//    arrays. Moving a vector keeps its storage where it is. So the span taken
//    of it stays valid as more are kept.
// 3. A texture becomes the id that the held textures give it. An index of
//    the host copy (size_t) becomes a uint32_t index. An IES profile becomes
//    its spans.
// 4. An updated prototype gives only the groups of members that its change
//    flags name (scene::kMeshMembers). The others stay empty spans, which the
//    device reads as "keep what you hold".
// 5. Build gathers the lists into one contract::prim::ChangeSet of spans over
//    them.

#include "umbra/render/frontend/commit/views.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/render/frontend/commit/ledger.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::commit {
namespace {

// Converts `index`, an index into an array of a host copy, into an index of
// a view. The GPU module takes such an index as 32 bits. No network has 2³²
// nodes.
std::uint32_t IndexOf(std::size_t index) {
  return static_cast<std::uint32_t>(index);
}

// The view of the IES profile `profile`, if any. Its TILT data stays on the
// host. The commit has already turned that data into each instance's tilt
// factor (include/umbra/render/frontend/ies/ies_tilt.h).
std::optional<contract::prim::IesProfile> IesProfileOf(
    const std::optional<scene::IesProfile>& profile UMBRA_LIFETIMEBOUND) {
  if (!profile.has_value()) {
    return std::nullopt;
  }
  return contract::prim::IesProfile{
      .vertical_angles = profile->vertical_angles,
      .horizontal_angles = profile->horizontal_angles,
      .candelas = profile->candelas,
      .power = profile->power,
      .normalization = profile->normalization,
  };
}

}  // namespace

contract::prim::TextureId ChangeSetBuilder::TextureIdOf(
    const scene::Texture& texture) const {
  return textures_->at(texture).id;
}

std::optional<contract::prim::TextureId> ChangeSetBuilder::TextureIdOf(
    const std::optional<scene::Texture>& texture) const {
  if (!texture.has_value()) {
    return std::nullopt;
  }
  return TextureIdOf(*texture);
}

contract::prim::Primvar ChangeSetBuilder::PrimvarOf(
    const scene::Primvar& primvar) {
  contract::prim::Primvar view{
      .name = primvar.name,
      .rate = primvar.rate,
      .components = primvar.components,
      .floats = {},
      .integers = {},
      .indices = primvar.indices,
  };
  if (const auto* const floats =
          std::get_if<scene::HostBuffer<float>>(&primvar.values)) {
    view.floats = *floats;
  } else if (const auto* const integers =
                 std::get_if<scene::HostBuffer<std::int32_t>>(
                     &primvar.values)) {
    view.integers = *integers;
  }
  return view;
}

std::span<const contract::prim::Primvar> ChangeSetBuilder::PrimvarsOf(
    const std::vector<scene::Primvar>& primvars) {
  // Most instances have no primvars of their own, so no array is kept for
  // them.
  if (primvars.empty()) {
    return {};
  }
  std::vector<contract::prim::Primvar> views;
  views.reserve(primvars.size());
  for (const scene::Primvar& primvar : primvars) {
    views.push_back(PrimvarOf(primvar));
  }
  return Keep(std::move(views));
}

template <typename Space>
std::span<const contract::prim::Placement<Space>> ChangeSetBuilder::InstancesOf(
    std::span<const scene::Placement<Space>> instances) {
  std::vector<contract::prim::Placement<Space>> views;
  views.reserve(instances.size());
  for (const scene::Placement<Space>& instance : instances) {
    views.push_back({
        .to_world = instance.to_world,
        .primvars = PrimvarsOf(instance.primvars),
    });
  }
  return Keep(std::move(views));
}

contract::prim::ParameterValue ChangeSetBuilder::ValueOf(
    const scene::ParameterValue& value) {
  return std::visit(
      [this]<typename T>(const T& held) -> contract::prim::ParameterValue {
        if constexpr (std::is_same_v<T, std::string>) {
          return std::string_view(held);
        } else if constexpr (std::is_same_v<T, scene::Texture>) {
          return TextureIdOf(held);
        } else if constexpr (std::is_same_v<T,
                                            scene::HostBuffer<std::int32_t>>) {
          return std::span<const std::int32_t>(held);
        } else if constexpr (std::is_same_v<T, scene::HostBuffer<float>>) {
          return std::span<const float>(held);
        } else if constexpr (std::is_same_v<T, std::vector<std::string>>) {
          // The host copy has no array of string_views to point at.
          return Keep(std::vector<std::string_view>(held.begin(), held.end()));
        } else {
          return held;
        }
      },
      value);
}

contract::prim::Light::Shape ChangeSetBuilder::ShapeOf(
    const scene::Light::Shape& shape) {
  return std::visit(
      [&]<typename T>(const T& held) -> contract::prim::Light::Shape {
        if constexpr (std::is_same_v<T, scene::Light::Sphere>) {
          return contract::prim::Light::Sphere{
              .radius = held.radius,
              .kind = held.kind,
          };
        } else if constexpr (std::is_same_v<T, scene::Light::Rect>) {
          return contract::prim::Light::Rect{
              .width = held.width,
              .height = held.height,
              .texture = TextureIdOf(held.texture),
          };
        } else if constexpr (std::is_same_v<T, scene::Light::Disk>) {
          return contract::prim::Light::Disk{.radius = held.radius};
        } else if constexpr (std::is_same_v<T, scene::Light::Cylinder>) {
          return contract::prim::Light::Cylinder{
              .length = held.length,
              .radius = held.radius,
          };
        } else if constexpr (std::is_same_v<T, scene::Light::Distant>) {
          return contract::prim::Light::Distant{
              .angular_diameter = held.angular_diameter,
          };
        } else if constexpr (std::is_same_v<T, scene::Light::Dome>) {
          return contract::prim::Light::Dome{
              .texture = TextureIdOf(held.texture),
              .format = held.format,
              .orientation = held.orientation,
              .portals = held.portals,
          };
        } else {
          // A portal is already the device's type, because it has no
          // texture.
          static_assert(std::is_same_v<T, scene::Light::Portal>);
          return held;
        }
      },
      shape);
}

contract::prim::Camera ChangeSetBuilder::CameraOf(
    contract::prim::CameraId prim_id, const scene::Camera& camera) {
  return {
      .id = prim_id,
      .path = camera.path,
      .projection = camera.projection,
      .camera_to_world = camera.camera_to_world,
      .focal_length = camera.focal_length,
      .aperture = camera.aperture,
      .aperture_offset = camera.aperture_offset,
      .clipping_range = camera.clipping_range,
      .f_stop = camera.f_stop,
      .focus_distance = camera.focus_distance,
      .exposure_scale = camera.exposure_scale,
  };
}

contract::prim::MaterialNode ChangeSetBuilder::NodeOf(
    const scene::MaterialNode& node) {
  std::vector<contract::prim::Parameter> parameters;
  parameters.reserve(node.parameters.size());
  for (const scene::Parameter& parameter : node.parameters) {
    parameters.push_back({
        .name = parameter.name,
        .value = ValueOf(parameter.value),
    });
  }
  std::vector<contract::prim::Connection> connections;
  connections.reserve(node.connections.size());
  for (const scene::Connection& connection : node.connections) {
    connections.push_back({
        .input = connection.input,
        .node = IndexOf(connection.node),
        .output = connection.output,
    });
  }
  return {
      .name = node.name,
      .kind = node.kind,
      .shader = node.shader,
      .parameters = Keep(std::move(parameters)),
      .connections = Keep(std::move(connections)),
  };
}

contract::prim::MaterialNetwork ChangeSetBuilder::MaterialOf(
    contract::prim::MaterialId prim_id, const scene::MaterialNetwork& network) {
  std::vector<contract::prim::MaterialNode> nodes;
  nodes.reserve(network.nodes.size());
  for (const scene::MaterialNode& node : network.nodes) {
    nodes.push_back(NodeOf(node));
  }
  return {
      .id = prim_id,
      .path = network.path,
      .nodes = Keep(std::move(nodes)),
      .surface =
          {
              .node = IndexOf(network.surface.node),
              .name = network.surface.name,
          },
  };
}

contract::prim::Light ChangeSetBuilder::LightOf(contract::prim::LightId prim_id,
                                                const scene::Light& light) {
  return {
      .id = prim_id,
      .path = light.path,
      .shape = ShapeOf(light.shape),
      .intensity = light.intensity,
      .exposure = light.exposure,
      .normalization = light.normalization,
      .color = light.color,
      .color_temperature = light.color_temperature,
      .cone_angle = light.cone_angle,
      .ies_profile = IesProfileOf(light.ies_profile),
      .instances = InstancesOf<base::math::Light>(light.instances),
      .tilt_factors = light.tilt_factors,
  };
}

std::span<const std::span<const contract::prim::Float3>>
ChangeSetBuilder::PointsOf(
    const std::vector<scene::HostBuffer<contract::prim::Float3>>& samples) {
  std::vector<std::span<const contract::prim::Float3>> points;
  points.reserve(samples.size());
  for (const scene::HostBuffer<contract::prim::Float3>& sample : samples) {
    points.emplace_back(sample);
  }
  return Keep(std::move(points));
}

// Every group of the prototype starts empty. A group is filled only when
// `changes` names it. Sidedness is a value rather than a span, and goes with
// topology.
contract::prim::Prototype ChangeSetBuilder::PrototypeOf(
    contract::prim::PrototypeId prim_id, const scene::Mesh& mesh,
    std::span<const scene::Instance> instances,
    contract::prim::ChangeFlags changes) {
  using contract::prim::HasAny;
  const scene::MeshMemberFlags& members = scene::kMeshMembers;
  contract::prim::Prototype prototype{
      .id = prim_id,
      .path = mesh.path,
      .points = {},
      .triangles = {},
      .source_faces = {},
      .face_vertex_counts = {},
      .normals = {},
      .primvars = {},
      .sidedness = contract::prim::Sidedness::kSingleSided,
      .materials = {},
      .triangle_materials = {},
      .instances = HasAny(changes, members.instances)
                       ? InstancesOf(instances)
                       : std::span<const contract::prim::Instance>(),
      .emission =
          HasAny(changes, members.emission) ? mesh.emission : std::nullopt,
  };
  if (HasAny(changes, members.points)) {
    prototype.points = PointsOf(mesh.points);
  }
  if (HasAny(changes, members.topology)) {
    prototype.triangles = mesh.triangles;
    prototype.source_faces = mesh.source_faces;
    prototype.face_vertex_counts = mesh.face_vertex_counts;
    prototype.sidedness = mesh.sidedness;
  }
  if (HasAny(changes, members.primvars)) {
    prototype.normals = PrimvarOf(mesh.normals);
    prototype.primvars = PrimvarsOf(mesh.primvars);
  }
  if (HasAny(changes, members.materials)) {
    prototype.materials = mesh.materials;
    prototype.triangle_materials = mesh.triangle_materials;
  }
  return prototype;
}

void ChangeSetBuilder::AddTexture(contract::prim::TextureId prim_id,
                                  const scene::Texture& texture) {
  texture_changes_.added.push_back({
      .id = prim_id,
      .file = texture.file,
      .color_space = texture.color_space,
  });
}

void ChangeSetBuilder::RemoveTexture(contract::prim::TextureId prim_id) {
  texture_changes_.removed.push_back(prim_id);
}

void ChangeSetBuilder::AddCamera(contract::prim::CameraId prim_id,
                                 const scene::Camera& camera) {
  cameras_.added.push_back(CameraOf(prim_id, camera));
}

void ChangeSetBuilder::UpdateCamera(contract::prim::CameraId prim_id,
                                    const scene::Camera& camera) {
  cameras_.updated.push_back(CameraOf(prim_id, camera));
}

void ChangeSetBuilder::RemoveCamera(contract::prim::CameraId prim_id) {
  cameras_.removed.push_back(prim_id);
}

void ChangeSetBuilder::AddMaterial(contract::prim::MaterialId prim_id,
                                   const scene::MaterialNetwork& network) {
  materials_.added.push_back(MaterialOf(prim_id, network));
}

void ChangeSetBuilder::UpdateMaterial(contract::prim::MaterialId prim_id,
                                      const scene::MaterialNetwork& network) {
  materials_.updated.push_back(MaterialOf(prim_id, network));
}

void ChangeSetBuilder::RemoveMaterial(contract::prim::MaterialId prim_id) {
  materials_.removed.push_back(prim_id);
}

void ChangeSetBuilder::AddLight(contract::prim::LightId prim_id,
                                const scene::Light& light) {
  lights_.added.push_back(LightOf(prim_id, light));
}

void ChangeSetBuilder::UpdateLight(contract::prim::LightId prim_id,
                                   const scene::Light& light) {
  lights_.updated.push_back(LightOf(prim_id, light));
}

void ChangeSetBuilder::RemoveLight(contract::prim::LightId prim_id) {
  lights_.removed.push_back(prim_id);
}

void ChangeSetBuilder::AddPrototype(
    contract::prim::PrototypeId prim_id, const scene::Mesh& mesh,
    std::span<const scene::Instance> instances) {
  added_prototypes_.push_back(
      PrototypeOf(prim_id, mesh, instances, scene::kWholeMesh));
}

void ChangeSetBuilder::UpdatePrototype(
    contract::prim::PrototypeId prim_id, const scene::Mesh& mesh,
    std::span<const scene::Instance> instances,
    contract::prim::ChangeFlags changes) {
  updated_prototypes_.push_back({
      .prototype = PrototypeOf(prim_id, mesh, instances, changes),
      .changes = changes,
  });
}

void ChangeSetBuilder::RemovePrototype(contract::prim::PrototypeId prim_id) {
  removed_prototypes_.push_back(prim_id);
}

contract::prim::ChangeSet ChangeSetBuilder::Build(
    const contract::prim::IdCounts& ids) const {
  return {
      .ids = ids,
      .prototypes =
          {
              .added = added_prototypes_,
              .updated = updated_prototypes_,
              .removed = removed_prototypes_,
          },
      .lights =
          {
              .added = lights_.added,
              .updated = lights_.updated,
              .removed = lights_.removed,
          },
      .materials =
          {
              .added = materials_.added,
              .updated = materials_.updated,
              .removed = materials_.removed,
          },
      .cameras =
          {
              .added = cameras_.added,
              .updated = cameras_.updated,
              .removed = cameras_.removed,
          },
      .textures =
          {
              .added = texture_changes_.added,
              .updated = texture_changes_.updated,
              .removed = texture_changes_.removed,
          },
  };
}

}  // namespace umbra::render::frontend::commit
