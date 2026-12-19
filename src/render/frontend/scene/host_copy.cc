// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The functions of the host copies that are not plain data. They give the
// number of values of a primvar, and the bytes a host copy holds.
// include/umbra/render/frontend/scene/host_copy.h explains host copies.
//
// 1. A primvar counts the numbers it holds, floats or integers alike. It
//    divides them by the components of a value. A primvar of no components
//    holds no values.
// 2. The bytes of an array are those of its elements. The size counts, not
//    the capacity: what the array holds, not what its allocation reserves.
//    The bytes of a string are its characters.
// 3. Each count goes to the kind that HostCopyStatistics names it under.

#include "umbra/render/frontend/scene/host_copy.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "umbra/contract/metric/frame_statistics.h"

namespace umbra::render::frontend::scene {
namespace {

// The bytes of the elements of `array`.
template <typename T>
std::uint64_t BytesOf(const std::vector<T>& array) {
  return array.size() * sizeof(T);
}

// The bytes of the values of `primvar`, floats or integers.
std::uint64_t ValueBytesOf(const Primvar& primvar) {
  return std::visit([](const auto& numbers) { return BytesOf(numbers); },
                    primvar.values);
}

// The bytes of the characters of `texture`'s strings.
std::uint64_t BytesOf(const Texture& texture) {
  return texture.file.size() + texture.color_space.size();
}

// The bytes that a parameter's value holds outside the Parameter, for a
// type held inline. There are none.
template <typename T>
std::uint64_t HeapBytesOf(const T& /*value*/) {
  return 0;
}

// The bytes of a string parameter's characters.
std::uint64_t HeapBytesOf(const std::string& text) { return text.size(); }

// The bytes of a texture parameter's strings.
std::uint64_t HeapBytesOf(const Texture& texture) { return BytesOf(texture); }

// The bytes of an array parameter's elements.
template <typename T>
std::uint64_t HeapBytesOf(const std::vector<T>& array) {
  return BytesOf(array);
}

// The bytes of a string array parameter: its strings and their characters.
std::uint64_t HeapBytesOf(const std::vector<std::string>& texts) {
  std::uint64_t bytes = BytesOf(texts);
  for (const std::string& text : texts) {
    bytes += text.size();
  }
  return bytes;
}

// The bytes `value` holds outside the Parameter: its characters, its
// texture's strings, or its array's elements.
std::uint64_t HeapBytesOf(const ParameterValue& value) {
  return std::visit([](const auto& held) { return HeapBytesOf(held); }, value);
}

// Adds the bytes `placements` hold to `bytes`: their transforms, and the
// values of their primvars.
template <typename Space>
void AddPlacementBytes(std::span<const Placement<Space>> placements,
                       contract::metric::HostCopyStatistics& bytes) {
  for (const Placement<Space>& placement : placements) {
    bytes.instances += BytesOf(placement.to_world);
    for (const Primvar& primvar : placement.primvars) {
      bytes.indices += BytesOf(primvar.indices);
      bytes.primvars += ValueBytesOf(primvar);
    }
  }
}

}  // namespace

std::size_t Primvar::Count() const {
  const std::size_t numbers =
      std::visit([](const auto& numbers) { return numbers.size(); }, values);
  // A primvar converted with no components holds no values. This guards
  // the division by zero.
  return components == 0 ? 0 : numbers / components;
}

void AddBytes(const Mesh& mesh, contract::metric::HostCopyStatistics& bytes) {
  for (const HostBuffer<Float3>& points : mesh.points) {
    bytes.points += BytesOf(points);
  }
  bytes.indices += BytesOf(mesh.triangles) + BytesOf(mesh.source_faces) +
                   BytesOf(mesh.face_vertex_counts) + BytesOf(mesh.materials) +
                   BytesOf(mesh.triangle_materials) +
                   BytesOf(mesh.normals.indices);
  bytes.primvars += ValueBytesOf(mesh.normals);
  for (const Primvar& primvar : mesh.primvars) {
    bytes.indices += BytesOf(primvar.indices);
    bytes.primvars += ValueBytesOf(primvar);
  }
}

void AddBytes(std::span<const Instance> instances,
              contract::metric::HostCopyStatistics& bytes) {
  AddPlacementBytes(instances, bytes);
}

void AddBytes(std::span<const LightInstance> instances,
              contract::metric::HostCopyStatistics& bytes) {
  AddPlacementBytes(instances, bytes);
}

void AddBytes(const Light& light, contract::metric::HostCopyStatistics& bytes) {
  std::uint64_t held =
      sizeof(Light) + light.path.size() + BytesOf(light.tilt_factors);
  if (const auto* const rect = std::get_if<Light::Rect>(&light.shape);
      rect != nullptr && rect->texture.has_value()) {
    held += BytesOf(*rect->texture);
  }
  if (const auto* const dome = std::get_if<Light::Dome>(&light.shape);
      dome != nullptr) {
    held += BytesOf(dome->portals) +
            (dome->texture.has_value() ? BytesOf(*dome->texture) : 0U);
  }
  if (light.ies_profile.has_value()) {
    const IesProfile& profile = *light.ies_profile;
    held += BytesOf(profile.vertical_angles) +
            BytesOf(profile.horizontal_angles) + BytesOf(profile.candelas);
    if (profile.tilt.has_value()) {
      held += BytesOf(profile.tilt->angles) + BytesOf(profile.tilt->factors);
    }
  }
  bytes.lights += held;
  AddBytes(light.instances, bytes);
}

void AddBytes(const Camera& camera,
              contract::metric::HostCopyStatistics& bytes) {
  bytes.cameras +=
      sizeof(Camera) + camera.path.size() + BytesOf(camera.camera_to_world);
}

void AddBytes(const MaterialNetwork& network,
              contract::metric::HostCopyStatistics& bytes) {
  std::uint64_t held = network.path.size() + BytesOf(network.nodes) +
                       network.surface.name.size();
  for (const MaterialNode& node : network.nodes) {
    held += node.name.size() + node.shader.size() + BytesOf(node.parameters) +
            BytesOf(node.connections);
    for (const Parameter& parameter : node.parameters) {
      held += parameter.name.size() + HeapBytesOf(parameter.value);
    }
    for (const Connection& connection : node.connections) {
      held += connection.input.size() + connection.output.size();
    }
  }
  bytes.materials += held;
}

}  // namespace umbra::render::frontend::scene
