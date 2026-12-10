// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device copies the prims of a change set into its own memory.
// See src/device/cpu/copies.h for why.
//
// How:
//
// 1. Each array a view points to is copied into a std::vector, which a
//    Storage keeps in the pool of its element type: the vector's elements
//    stay where they are as the pool grows, so the span into it stays
//    valid.
// 2. Views that hold views (instances and their primvars, motion samples
//    of points, material nodes and their parameters) are copied from the
//    inside out, each level's array kept after its elements are copied.
// 3. A prototype's groups of members each have a storage of their own: an
//    update clears and copies again only the groups its flags name. Points
//    are copied with the topology too, since a new topology comes with its
//    points.
// 4. Each storage counts the bytes of the arrays it keeps, so a copy can
//    say what it copied, and the device what it holds.

#include "copies.h"

#include <cstdint>
#include <span>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"

namespace umbra::device::cpu::internal {
namespace {

using ::umbra::device::ChangeFlags;
using ::umbra::device::HasAny;

// A copy of `primvar`, its name and values in `storage`.
device::Primvar CopyPrimvar(const device::Primvar& primvar, Storage& storage) {
  return {
      .name = storage.Keep(primvar.name),
      .rate = primvar.rate,
      .components = primvar.components,
      .floats = storage.Keep(primvar.floats),
      .integers = storage.Keep(primvar.integers),
      .indices = storage.Keep(primvar.indices),
  };
}

// Copies of `primvars`, and the array of them, in `storage`.
std::span<const device::Primvar> CopyPrimvars(
    std::span<const device::Primvar> primvars, Storage& storage) {
  std::vector<device::Primvar> copies;
  copies.reserve(primvars.size());
  for (const device::Primvar& primvar : primvars) {
    copies.push_back(CopyPrimvar(primvar, storage));
  }
  return storage.Own(std::move(copies));
}

// Copies of `instances`, each with its transforms, one per motion sample,
// and its primvars, in `storage`.
std::span<const device::Instance> CopyInstances(
    std::span<const device::Instance> instances, Storage& storage) {
  std::vector<device::Instance> copies;
  copies.reserve(instances.size());
  for (const device::Instance& instance : instances) {
    copies.push_back({
        .object_to_world = storage.Keep(instance.object_to_world),
        .primvars = CopyPrimvars(instance.primvars, storage),
    });
  }
  return storage.Own(std::move(copies));
}

// Copies of the points of each motion sample, and the array of their
// spans, in `storage`.
std::span<const std::span<const device::Float3>> CopyPoints(
    std::span<const std::span<const device::Float3>> samples,
    Storage& storage) {
  std::vector<std::span<const device::Float3>> copies;
  copies.reserve(samples.size());
  for (const std::span<const device::Float3> sample : samples) {
    copies.push_back(storage.Keep(sample));
  }
  return storage.Own(std::move(copies));
}

// Replaces `copy`'s topology group (kTopology) with `prototype`'s.
void CopyTopology(const device::Prototype& prototype, PrototypeCopy& copy) {
  copy.topology.Clear();
  copy.view.triangles = copy.topology.Keep(prototype.triangles);
  copy.view.source_faces = copy.topology.Keep(prototype.source_faces);
  copy.view.face_vertex_counts =
      copy.topology.Keep(prototype.face_vertex_counts);
  copy.view.sidedness = prototype.sidedness;
}

// Replaces `copy`'s points group (kPoints) with `prototype`'s.
void CopyPointsOf(const device::Prototype& prototype, PrototypeCopy& copy) {
  copy.points.Clear();
  copy.view.points = CopyPoints(prototype.points, copy.points);
}

// Replaces `copy`'s placement group (kPlacement) with `prototype`'s.
void CopyPlacement(const device::Prototype& prototype, PrototypeCopy& copy) {
  copy.placement.Clear();
  copy.view.instances = CopyInstances(prototype.instances, copy.placement);
}

// Replaces `copy`'s primvars group (kPrimvars) with `prototype`'s.
void CopyPrimvarsOf(const device::Prototype& prototype, PrototypeCopy& copy) {
  copy.primvars.Clear();
  copy.view.normals = CopyPrimvar(prototype.normals, copy.primvars);
  copy.view.primvars = CopyPrimvars(prototype.primvars, copy.primvars);
}

// Replaces `copy`'s materials group (kMaterials) with `prototype`'s.
void CopyMaterials(const device::Prototype& prototype, PrototypeCopy& copy) {
  copy.materials.Clear();
  copy.view.materials = copy.materials.Keep(prototype.materials);
  copy.view.triangle_materials =
      copy.materials.Keep(prototype.triangle_materials);
}

// Copies of `texts`, and the array of them, in `storage`.
std::span<const std::string_view> CopyTexts(
    std::span<const std::string_view> texts, Storage& storage) {
  std::vector<std::string_view> copies;
  copies.reserve(texts.size());
  for (const std::string_view text : texts) {
    copies.push_back(storage.Keep(text));
  }
  return storage.Own(std::move(copies));
}

// Whether T is a span of constant elements: the parameter values that point
// to an array, which a copy must keep.
template <typename T>
inline constexpr bool kIsSpan = false;
template <typename T>
inline constexpr bool kIsSpan<std::span<const T>> = true;

// A copy of a material parameter's value: an array or a string kept in
// `storage`, a scalar or a vector as it is.
device::ParameterValue CopyValue(const device::ParameterValue& value,
                                 Storage& storage) {
  return std::visit(
      [&storage](const auto& alternative) -> device::ParameterValue {
        using T = std::decay_t<decltype(alternative)>;
        if constexpr (std::is_same_v<T, std::span<const std::string_view>>) {
          return CopyTexts(alternative, storage);
        } else if constexpr (std::is_same_v<T, std::string_view> ||
                             kIsSpan<T>) {
          return storage.Keep(alternative);
        } else {
          return alternative;
        }
      },
      value);
}

// Copies of a node's `parameters`, names and values, in `storage`.
std::span<const device::Parameter> CopyParameters(
    std::span<const device::Parameter> parameters, Storage& storage) {
  std::vector<device::Parameter> copies;
  copies.reserve(parameters.size());
  for (const device::Parameter& parameter : parameters) {
    copies.push_back({
        .name = storage.Keep(parameter.name),
        .value = CopyValue(parameter.value, storage),
    });
  }
  return storage.Own(std::move(copies));
}

// Copies of a node's `connections`, in `storage`; the node they come from
// is an index, copied as it is.
std::span<const device::Connection> CopyConnections(
    std::span<const device::Connection> connections, Storage& storage) {
  std::vector<device::Connection> copies;
  copies.reserve(connections.size());
  for (const device::Connection& connection : connections) {
    copies.push_back({
        .input = storage.Keep(connection.input),
        .node = connection.node,
        .output = storage.Keep(connection.output),
    });
  }
  return storage.Own(std::move(copies));
}

// Copies of a material network's `nodes`, each with its shader, parameters
// and connections, in `storage`.
std::span<const device::MaterialNode> CopyNodes(
    std::span<const device::MaterialNode> nodes, Storage& storage) {
  std::vector<device::MaterialNode> copies;
  copies.reserve(nodes.size());
  for (const device::MaterialNode& node : nodes) {
    copies.push_back({
        .name = storage.Keep(node.name),
        .kind = node.kind,
        .shader = storage.Keep(node.shader),
        .parameters = CopyParameters(node.parameters, storage),
        .connections = CopyConnections(node.connections, storage),
    });
  }
  return storage.Own(std::move(copies));
}

}  // namespace

std::string_view Storage::Keep(std::string_view text) {
  if (text.empty()) {
    return {};
  }
  const std::span<const char> kept =
      Own(std::vector<char>(text.begin(), text.end()));
  return {kept.data(), kept.size()};
}

void Storage::Clear() {
  std::apply([](auto&... pools) { (pools.clear(), ...); }, pools_);
  bytes_ = 0;
}

std::uint64_t BytesOf(const PrototypeCopy& copy) {
  return copy.path.bytes() + copy.placement.bytes() + copy.points.bytes() +
         copy.topology.bytes() + copy.primvars.bytes() + copy.materials.bytes();
}

std::uint64_t CopyPrototype(const device::Prototype& prototype,
                            PrototypeCopy& copy) {
  copy.path.Clear();
  copy.view.id = prototype.id;
  copy.view.path = copy.path.Keep(prototype.path);
  CopyPointsOf(prototype, copy);
  CopyTopology(prototype, copy);
  CopyPrimvarsOf(prototype, copy);
  CopyMaterials(prototype, copy);
  CopyPlacement(prototype, copy);
  copy.view.emission = prototype.emission;
  return BytesOf(copy);
}

std::uint64_t UpdatePrototype(const device::UpdatedPrototype& updated,
                              PrototypeCopy& copy) {
  const device::Prototype& prototype = updated.prototype;
  // Each group copied starts from a cleared storage, so its bytes after
  // the copy are those copied.
  std::uint64_t copied = 0;
  if (HasAny(updated.changes, ChangeFlags::kTopology)) {
    CopyTopology(prototype, copy);
    copied += copy.topology.bytes();
  }
  // A new topology indexes new points: both are copied.
  if (HasAny(updated.changes, ChangeFlags::kTopology | ChangeFlags::kPoints)) {
    CopyPointsOf(prototype, copy);
    copied += copy.points.bytes();
  }
  if (HasAny(updated.changes, ChangeFlags::kPrimvars)) {
    CopyPrimvarsOf(prototype, copy);
    copied += copy.primvars.bytes();
  }
  if (HasAny(updated.changes, ChangeFlags::kMaterials)) {
    CopyMaterials(prototype, copy);
    copied += copy.materials.bytes();
  }
  if (HasAny(updated.changes, ChangeFlags::kPlacement)) {
    CopyPlacement(prototype, copy);
    copied += copy.placement.bytes();
  }
  if (HasAny(updated.changes, ChangeFlags::kEmission)) {
    copy.view.emission = prototype.emission;
  }
  return copied;
}

device::Light CopyOf(const device::Light& light, Storage& storage) {
  device::Light copy = light;
  copy.path = storage.Keep(light.path);
  copy.instances = CopyInstances(light.instances, storage);
  copy.tilt_factors = storage.Keep(light.tilt_factors);
  if (auto* const dome = std::get_if<device::Light::Dome>(&copy.shape)) {
    dome->portals = storage.Keep(dome->portals);
  }
  if (copy.ies_profile.has_value()) {
    device::IesProfile& profile = *copy.ies_profile;
    profile.vertical_angles = storage.Keep(profile.vertical_angles);
    profile.horizontal_angles = storage.Keep(profile.horizontal_angles);
    profile.candelas = storage.Keep(profile.candelas);
  }
  return copy;
}

device::Camera CopyOf(const device::Camera& camera, Storage& storage) {
  device::Camera copy = camera;
  copy.path = storage.Keep(camera.path);
  copy.camera_to_world = storage.Keep(camera.camera_to_world);
  return copy;
}

device::MaterialNetwork CopyOf(const device::MaterialNetwork& material,
                               Storage& storage) {
  return {
      .id = material.id,
      .path = storage.Keep(material.path),
      .nodes = CopyNodes(material.nodes, storage),
      .surface =
          {
              .node = material.surface.node,
              .name = storage.Keep(material.surface.name),
          },
  };
}

device::Texture CopyOf(const device::Texture& texture, Storage& storage) {
  return {
      .id = texture.id,
      .file = storage.Keep(texture.file),
      .color_space = storage.Keep(texture.color_space),
  };
}

}  // namespace umbra::device::cpu::internal
