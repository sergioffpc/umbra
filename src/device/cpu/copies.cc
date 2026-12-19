// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device copies the prims of a change set into its own memory.
// See src/device/cpu/copies.h for why.
//
// How:
//
// 1. Each array a view points to is copied into a Storage, a monotonic
//    arena.
//    a. The storage bumps a pointer through the chunk it has open.
//    b. When the array does not fit, it opens a new chunk. The new chunk is
//       twice the size of the last, up to kLargestChunk.
//    c. An array larger than that new chunk would be gets a chunk of its
//       own, sized to it. So a large mesh's arrays waste nothing.
//    d. An array never moves once copied. So the span into it stays valid
//       until the storage is cleared, which frees every chunk at once.
//    e. The thread that copies into a chunk allocates it and writes it
//       first. That thread is one of the device's arena, so the chunk's
//       pages land on the device's node.
// 2. Some views hold views: instances and their primvars, motion samples of
//    points, material nodes and their parameters. The storage allocates the
//    outer array first. Then it makes each element from copies of the
//    arrays that the element points to.
// 3. Each group of a prototype's members has a storage of its own. An
//    update clears and copies again only the groups its flags name. Points
//    are copied with the topology too, since a new topology comes with its
//    points.
// 4. Each storage counts the bytes of the chunks it allocates. The room
//    left in the open chunk counts too. So a copy can say what it copied,
//    and the device what it holds.

#include "copies.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <span>
#include <string_view>
#include <type_traits>
#include <variant>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"

namespace umbra::device::cpu::internal {
namespace {

using ::umbra::contract::prim::ChangeFlags;
using ::umbra::contract::prim::HasAny;

// Returns a copy of `primvar`, with its name and values in `storage`.
contract::prim::Primvar CopyPrimvar(const contract::prim::Primvar& primvar,
                                    Storage& storage) {
  return {
      .name = storage.Keep(primvar.name),
      .rate = primvar.rate,
      .components = primvar.components,
      .floats = storage.Keep(primvar.floats),
      .integers = storage.Keep(primvar.integers),
      .indices = storage.Keep(primvar.indices),
  };
}

// Returns copies of `primvars`, and the array of them, in `storage`.
std::span<const contract::prim::Primvar> CopyPrimvars(
    std::span<const contract::prim::Primvar> primvars, Storage& storage) {
  return storage.KeepEach(primvars,
                          [&storage](const contract::prim::Primvar& primvar) {
                            return CopyPrimvar(primvar, storage);
                          });
}

// Returns copies of `instances`, of a prototype or of a light, in
// `storage`. Each copy has its transforms, one per motion sample, and its
// primvars.
template <typename Space>
std::span<const contract::prim::Placement<Space>> CopyInstances(
    std::span<const contract::prim::Placement<Space>> instances,
    Storage& storage) {
  return storage.KeepEach(
      instances, [&storage](const contract::prim::Placement<Space>& instance) {
        return contract::prim::Placement<Space>{
            .to_world = storage.Keep(instance.to_world),
            .primvars = CopyPrimvars(instance.primvars, storage),
        };
      });
}

// Returns copies of the points of each motion sample, and the array of
// their spans, in `storage`.
std::span<const std::span<const contract::prim::Float3>> CopyPoints(
    std::span<const std::span<const contract::prim::Float3>> samples,
    Storage& storage) {
  return storage.KeepEach(
      samples,
      [&storage](const std::span<const contract::prim::Float3> sample) {
        return storage.Keep(sample);
      });
}

// Replaces `copy`'s topology group (kTopology) with `prototype`'s.
void CopyTopology(const contract::prim::Prototype& prototype,
                  PrototypeCopy& copy) {
  copy.topology.Clear();
  copy.view.triangles = copy.topology.Keep(prototype.triangles);
  copy.view.source_faces = copy.topology.Keep(prototype.source_faces);
  copy.view.face_vertex_counts =
      copy.topology.Keep(prototype.face_vertex_counts);
  copy.view.sidedness = prototype.sidedness;
}

// Replaces `copy`'s points group (kPoints) with `prototype`'s.
void CopyPointsOf(const contract::prim::Prototype& prototype,
                  PrototypeCopy& copy) {
  copy.points.Clear();
  copy.view.points = CopyPoints(prototype.points, copy.points);
}

// Replaces `copy`'s placement group (kPlacement) with `prototype`'s.
void CopyPlacement(const contract::prim::Prototype& prototype,
                   PrototypeCopy& copy) {
  copy.placement.Clear();
  copy.view.instances = CopyInstances(prototype.instances, copy.placement);
}

// Replaces `copy`'s primvars group (kPrimvars) with `prototype`'s.
void CopyPrimvarsOf(const contract::prim::Prototype& prototype,
                    PrototypeCopy& copy) {
  copy.primvars.Clear();
  copy.view.normals = CopyPrimvar(prototype.normals, copy.primvars);
  copy.view.primvars = CopyPrimvars(prototype.primvars, copy.primvars);
}

// Replaces `copy`'s materials group (kMaterials) with `prototype`'s.
void CopyMaterials(const contract::prim::Prototype& prototype,
                   PrototypeCopy& copy) {
  copy.materials.Clear();
  copy.view.materials = copy.materials.Keep(prototype.materials);
  copy.view.triangle_materials =
      copy.materials.Keep(prototype.triangle_materials);
}

// Returns copies of `texts`, and the array of them, in `storage`.
std::span<const std::string_view> CopyTexts(
    std::span<const std::string_view> texts, Storage& storage) {
  return storage.KeepEach(texts, [&storage](const std::string_view text) {
    return storage.Keep(text);
  });
}

// Whether T is a span of constant elements. Such parameter values point to
// an array, which a copy must keep.
template <typename T>
inline constexpr bool kIsSpan = false;
template <typename T>
inline constexpr bool kIsSpan<std::span<const T>> = true;

// Returns a copy of a material parameter's value. An array or a string is
// kept in `storage`. A scalar or a vector is copied as it is.
contract::prim::ParameterValue CopyValue(
    const contract::prim::ParameterValue& value, Storage& storage) {
  return std::visit(
      [&storage](const auto& alternative) -> contract::prim::ParameterValue {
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

// Returns copies of a node's `parameters`, names and values, in `storage`.
std::span<const contract::prim::Parameter> CopyParameters(
    std::span<const contract::prim::Parameter> parameters, Storage& storage) {
  return storage.KeepEach(
      parameters, [&storage](const contract::prim::Parameter& parameter) {
        return contract::prim::Parameter{
            .name = storage.Keep(parameter.name),
            .value = CopyValue(parameter.value, storage),
        };
      });
}

// Returns copies of a node's `connections`, in `storage`. The node they
// come from is an index, copied as it is.
std::span<const contract::prim::Connection> CopyConnections(
    std::span<const contract::prim::Connection> connections, Storage& storage) {
  return storage.KeepEach(
      connections, [&storage](const contract::prim::Connection& connection) {
        return contract::prim::Connection{
            .input = storage.Keep(connection.input),
            .node = connection.node,
            .output = storage.Keep(connection.output),
        };
      });
}

// Returns copies of a material network's `nodes`, in `storage`. Each copy
// has its shader, parameters and connections.
std::span<const contract::prim::MaterialNode> CopyNodes(
    std::span<const contract::prim::MaterialNode> nodes, Storage& storage) {
  return storage.KeepEach(
      nodes, [&storage](const contract::prim::MaterialNode& node) {
        return contract::prim::MaterialNode{
            .name = storage.Keep(node.name),
            .kind = node.kind,
            .shader = storage.Keep(node.shader),
            .parameters = CopyParameters(node.parameters, storage),
            .connections = CopyConnections(node.connections, storage),
        };
      });
}

}  // namespace

std::string_view Storage::Keep(std::string_view text) {
  const std::span<const char> kept =
      Keep(std::span<const char>(text.data(), text.size()));
  return {kept.data(), kept.size()};
}

std::span<std::byte> Storage::NewChunk(std::size_t size) {
  // operator new's own alignment already meets the arrays'.
  static_assert(__STDCPP_DEFAULT_NEW_ALIGNMENT__ >=
                contract::prim::kBufferAlignment);
  const Chunk& chunk =
      chunks_.emplace_back(std::make_unique_for_overwrite<ChunkBytes>(size));
  bytes_ += base::quantity::Bytes(size);
  // SAFETY: the chunk just allocated holds `size` bytes.
  UMBRA_UNSAFE_BUFFER_BEGIN
  return {chunk.get(), size};
  UMBRA_UNSAFE_BUFFER_END
}

std::span<std::byte> Storage::Bytes(std::size_t size) {
  const std::size_t aligned = (size + contract::prim::kBufferAlignment - 1) &
                              ~(contract::prim::kBufferAlignment - 1);
  if (aligned > open_.size()) {
    const std::size_t grown =
        open_size_ == 0 ? kFirstChunk : std::min(2 * open_size_, kLargestChunk);
    if (aligned > grown) {
      // An array larger than the new open chunk would be gets a chunk of
      // its own. The open chunk stays open for the small arrays after it.
      return NewChunk(aligned);
    }
    open_ = NewChunk(grown);
    open_size_ = grown;
  }
  const std::span<std::byte> bytes = open_.first(aligned);
  open_ = open_.subspan(aligned);
  return bytes;
}

void Storage::Clear() {
  chunks_.clear();
  open_ = {};
  open_size_ = 0;
  bytes_ = {};
}

base::quantity::Bytes BytesOf(const PrototypeCopy& copy) {
  return copy.path.bytes() + copy.placement.bytes() + copy.points.bytes() +
         copy.topology.bytes() + copy.primvars.bytes() + copy.materials.bytes();
}

base::quantity::Bytes CopyPrototype(const contract::prim::Prototype& prototype,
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

base::quantity::Bytes UpdatePrototype(
    const contract::prim::UpdatedPrototype& updated, PrototypeCopy& copy) {
  const contract::prim::Prototype& prototype = updated.prototype;
  // Each group copied starts from a cleared storage. So its bytes after the
  // copy are those copied.
  base::quantity::Bytes copied;
  if (HasAny(updated.changes, ChangeFlags::kTopology)) {
    CopyTopology(prototype, copy);
    copied += copy.topology.bytes();
  }
  // A new topology indexes new points, so both are copied.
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

contract::prim::Light CopyOf(const contract::prim::Light& light,
                             Storage& storage) {
  contract::prim::Light copy = light;
  copy.path = storage.Keep(light.path);
  copy.instances = CopyInstances(light.instances, storage);
  copy.tilt_factors = storage.Keep(light.tilt_factors);
  if (auto* const dome =
          std::get_if<contract::prim::Light::Dome>(&copy.shape)) {
    dome->portals = storage.Keep(dome->portals);
  }
  if (copy.ies_profile.has_value()) {
    contract::prim::IesProfile& profile = *copy.ies_profile;
    profile.vertical_angles = storage.Keep(profile.vertical_angles);
    profile.horizontal_angles = storage.Keep(profile.horizontal_angles);
    profile.candelas = storage.Keep(profile.candelas);
  }
  return copy;
}

contract::prim::Camera CopyOf(const contract::prim::Camera& camera,
                              Storage& storage) {
  contract::prim::Camera copy = camera;
  copy.path = storage.Keep(camera.path);
  copy.camera_to_world = storage.Keep(camera.camera_to_world);
  return copy;
}

contract::prim::MaterialNetwork CopyOf(
    const contract::prim::MaterialNetwork& material, Storage& storage) {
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

contract::prim::Texture CopyOf(const contract::prim::Texture& texture,
                               Storage& storage) {
  return {
      .id = texture.id,
      .file = storage.Keep(texture.file),
      .color_space = storage.Keep(texture.color_space),
  };
}

}  // namespace umbra::device::cpu::internal
