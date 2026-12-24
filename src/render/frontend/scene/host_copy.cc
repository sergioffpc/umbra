// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The functions of the host copies: how many values a primvar has, and how many
// bytes a host copy holds. include/umbra/render/frontend/scene/host_copy.h
// explains host copies. The byte counts say what fills the host's memory as a
// commit starts.
//
// 1. A primvar's count is the numbers it holds, floats or integers alike,
//    divided by the components of a value. With 12 floats and 3 components
//    per value, it has 4 values. A primvar of no components has none.
// 2. The bytes of an array are those of its elements. The size counts, not the
//    capacity: what the array holds, not what its allocation reserves. The
//    bytes of a string are its characters.
// 3. Each count goes to the kind that HostCopyStatistics names it under
//    (include/umbra/contract/metric/frame_statistics.h). A mesh's points go to
//    `points`, and its triangles to `indices`.
// 4. A light, a camera and a material's nodes also count their own structs. A
//    mesh and a placement count only their numeric arrays.

#include "umbra/render/frontend/scene/host_copy.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/frame_statistics.h"

namespace umbra::render::frontend::scene {
namespace {

using ::umbra::base::quantity::Bytes;

// The bytes of the elements of `array`.
template <typename T>
Bytes BytesOf(const std::vector<T>& array) {
  return base::quantity::BytesOf<T>(array.size());
}

// The bytes of the characters of `text`.
Bytes TextBytes(std::string_view text) {
  return base::quantity::BytesOf<char>(text.size());
}

// The bytes of the values of `primvar`, floats or integers.
Bytes ValueBytesOf(const Primvar& primvar) {
  return std::visit([](const auto& numbers) { return BytesOf(numbers); },
                    primvar.values);
}

// The bytes of the characters of `texture`'s strings.
Bytes BytesOf(const Texture& texture) {
  return TextBytes(texture.file) + TextBytes(texture.color_space);
}

// The bytes that a parameter's value holds outside the Parameter, for a type
// such as float, which the Parameter itself holds. There are none.
template <typename T>
Bytes HeapBytesOf(const T& /*value*/) {
  return {};
}

// The bytes of a string parameter's characters.
Bytes HeapBytesOf(const std::string& text) { return TextBytes(text); }

// The bytes of a texture parameter's strings.
Bytes HeapBytesOf(const Texture& texture) { return BytesOf(texture); }

// The bytes of an array parameter's elements.
template <typename T>
Bytes HeapBytesOf(const std::vector<T>& array) {
  return BytesOf(array);
}

// The bytes of a string array parameter: its strings and their characters.
Bytes HeapBytesOf(const std::vector<std::string>& texts) {
  Bytes bytes = BytesOf(texts);
  for (const std::string& text : texts) {
    bytes += TextBytes(text);
  }
  return bytes;
}

// The bytes `value` holds outside the Parameter: its characters, its
// texture's strings, or its array's elements.
Bytes HeapBytesOf(const ParameterValue& value) {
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
  return components == contract::prim::ComponentCount()
             ? 0
             : numbers / components.Value();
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
  Bytes held = base::quantity::BytesOf<Light>(1) + TextBytes(light.path) +
               BytesOf(light.tilt_factors);
  if (const auto* const rect = std::get_if<Light::Rect>(&light.shape);
      rect != nullptr && rect->texture.has_value()) {
    held += BytesOf(*rect->texture);
  }
  if (const auto* const dome = std::get_if<Light::Dome>(&light.shape);
      dome != nullptr) {
    held += BytesOf(dome->portals) +
            (dome->texture.has_value() ? BytesOf(*dome->texture) : Bytes());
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
  bytes.cameras += base::quantity::BytesOf<Camera>(1) + TextBytes(camera.path) +
                   BytesOf(camera.camera_to_world);
}

void AddBytes(const MaterialNetwork& network,
              contract::metric::HostCopyStatistics& bytes) {
  Bytes held = TextBytes(network.path) + BytesOf(network.nodes) +
               TextBytes(network.surface.name);
  for (const MaterialNode& node : network.nodes) {
    held += TextBytes(node.name) + TextBytes(node.shader) +
            BytesOf(node.parameters) + BytesOf(node.connections);
    for (const Parameter& parameter : node.parameters) {
      held += TextBytes(parameter.name) + HeapBytesOf(parameter.value);
    }
    for (const Connection& connection : node.connections) {
      held += TextBytes(connection.input) + TextBytes(connection.output);
    }
  }
  bytes.materials += held;
}

}  // namespace umbra::render::frontend::scene
