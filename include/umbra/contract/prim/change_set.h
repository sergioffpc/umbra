// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The change set lists what the render delegate hands every device at a
// commit. It holds the prims added, updated and removed since the last
// commit, by id (docs/adr/0013-devices-render-from-their-own-memory.md). A
// change set is a view: its spans point into the host copies. The host copies
// live until every device has committed the change set. This file and
// include/umbra/device/memory/id_table.h own the theory of change sets, and of
// how they apply by id.
//
// An interactive render, or an animation, changes a few prims from one frame
// to the next. Handing every device the whole stage at each commit would copy
// and rebuild everything. The change set hands a device only the difference.
// A device keeps its own copy of every prim it was given
// (include/umbra/device/pipeline/device.h says why). The device applies each
// change set to that copy. After each commit, the device's copy equals the
// prims that the render delegate holds.
//
// Prims are named by ids, not by paths. An id is a dense integer per kind.
// The render delegate assigns it, reuses it once it is freed, and keeps it
// the same on every device. Dense ids let a device keep each kind in a table
// indexed by id (include/umbra/device/memory/id_table.h). They also let render
// data refer to another prim by a plain integer, such as a prototype to its
// materials. That integer means the same on every device and in every
// device's memory.
//
// A prim that changes is either replaced whole or updated in part:
//
// - Lights, materials and cameras are replaced whole.
// - A prototype is updated in part. Its change flags name the members that
//   changed. The change set gives only those members, and the device keeps
//   the rest of its copy.
//
// The change flags also decide a device's work. New points refit an
// acceleration structure. A new material rebuilds none
// (include/umbra/device/memory/accel_update.h).
//
// Each struct of the change set lists its members beside its definition, as
// the prims do (include/umbra/contract/prim/members.h).

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <tuple>

#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/members.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::prim {

// What changed in an updated prototype, as flags. A device rebuilds or
// refits only what the flags name. Each flag also names the members of
// UpdatedPrototype that the change set gives (see UpdatedPrototype).
class ChangeFlags {
 public:
  // No change. An update never has these flags, since it changes something.
  static const ChangeFlags kNone;
  // Its instances, or their transforms, changed.
  static const ChangeFlags kPlacement;
  // Its points changed, and its topology did not.
  static const ChangeFlags kPoints;
  // Its triangles changed, and its points with them. It comes with
  // kPrimvars and kMaterials, whose values follow the triangles.
  static const ChangeFlags kTopology;
  // Its normals or another primvar changed.
  static const ChangeFlags kPrimvars;
  // Its material, or a material of one of its subsets, changed.
  static const ChangeFlags kMaterials;
  // Its emission changed, or it gained or lost one.
  static const ChangeFlags kEmission;

  constexpr ChangeFlags() = default;

  // The flags of both.
  [[nodiscard]] friend constexpr ChangeFlags operator|(ChangeFlags lhs,
                                                       ChangeFlags rhs) {
    return ChangeFlags(static_cast<Bits>(lhs.bits_ | rhs.bits_));
  }
  [[nodiscard]] friend constexpr bool operator==(ChangeFlags lhs,
                                                 ChangeFlags rhs) = default;

  friend constexpr bool HasAny(ChangeFlags flags, ChangeFlags wanted);

 private:
  // The flags as bits, one bit per flag. Six bits are in use.
  using Bits = std::uint8_t;

  // Private, so that the only flags are the named constants and their
  // unions.
  constexpr explicit ChangeFlags(Bits bits) : bits_(bits) {}

  // The bit of each flag set.
  Bits bits_ = 0;
};

inline constexpr ChangeFlags ChangeFlags::kNone{};
inline constexpr ChangeFlags ChangeFlags::kPlacement{1U << 0U};
inline constexpr ChangeFlags ChangeFlags::kPoints{1U << 1U};
inline constexpr ChangeFlags ChangeFlags::kTopology{1U << 2U};
inline constexpr ChangeFlags ChangeFlags::kPrimvars{1U << 3U};
inline constexpr ChangeFlags ChangeFlags::kMaterials{1U << 4U};
inline constexpr ChangeFlags ChangeFlags::kEmission{1U << 5U};

// Whether `flags` holds any of `wanted`.
[[nodiscard]] constexpr bool HasAny(ChangeFlags flags, ChangeFlags wanted) {
  return (flags.bits_ & wanted.bits_) != 0U;
}

// Every flag. Whatever an update changes, one of these flags names it.
inline constexpr ChangeFlags kEveryChange =
    ChangeFlags::kPlacement | ChangeFlags::kPoints | ChangeFlags::kTopology |
    ChangeFlags::kPrimvars | ChangeFlags::kMaterials | ChangeFlags::kEmission;

// An updated prototype, and what changed in it. The update gives the
// prototype's id and path, and the members that its flags name. The other
// members are empty. Each flag gives these members:
//
// - kPlacement: instances;
// - kPoints: points;
// - kTopology: points, triangles, source_faces, face_vertex_counts and
//   sidedness;
// - kPrimvars: normals and primvars;
// - kMaterials: materials and triangle_materials;
// - kEmission: emission, none when it no longer emits.
//
// A device keeps the rest of its copy of the prototype.
struct UpdatedPrototype {
  // The prototype's id and path, and the members `changes` names.
  Prototype prototype;
  // What changed: at least one flag.
  ChangeFlags changes = ChangeFlags::kNone;
};

// The members of an update, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const UpdatedPrototype& update) {
  const auto& [prototype, changes] = update;
  return std::tie(prototype, changes);
}

// The flags that give each member of a Prototype, in the order of its member
// list. An update gives a member when its flags hold any of the member's
// flags, as UpdatedPrototype lists them. Every update gives the id and the
// path. Code that keeps a whole copy of a prototype updated in part reads
// each member's flags here. The change set check does so for its record of
// each prototype (src/device/validation/check_state.cc).
inline constexpr auto kPrototypeMemberChanges = std::to_array<ChangeFlags>({
    kEveryChange,                                   // id
    kEveryChange,                                   // path
    ChangeFlags::kPoints | ChangeFlags::kTopology,  // points
    ChangeFlags::kTopology,                         // triangles
    ChangeFlags::kTopology,                         // source_faces
    ChangeFlags::kTopology,                         // face_vertex_counts
    ChangeFlags::kPrimvars,                         // normals
    ChangeFlags::kPrimvars,                         // primvars
    ChangeFlags::kTopology,                         // sidedness
    ChangeFlags::kMaterials,                        // materials
    ChangeFlags::kMaterials,                        // triangle_materials
    ChangeFlags::kPlacement,                        // instances
    ChangeFlags::kEmission,                         // emission
});
static_assert(kPrototypeMemberChanges.size() == kMemberCount<Prototype>,
              "one entry per member of Prototype's member list");

// The prims of one kind added, updated and removed. A light, a material or
// a camera is updated whole. A texture is never updated: it is added when a
// material or a light first reads its file, and removed when none does.
template <typename View, typename Id>
struct Changes {
  // The prims new to the devices, whole, each under an id no device holds.
  std::span<const View> added;
  // The prims replaced whole, each under an id that every device holds.
  // Each id appears at most once.
  std::span<const View> updated;
  // The ids of the prims gone, which every device holds and drops.
  std::span<const Id> removed;
};

// The members of the changes of one kind, in order (see
// include/umbra/contract/prim/members.h).
template <typename View, typename Id>
[[nodiscard]] auto Members(const Changes<View, Id>& changes) {
  const auto& [added, updated, removed] = changes;
  return std::tie(added, updated, removed);
}

// The prototypes added, updated and removed. As Changes, but an update gives
// only what changed, with its change flags.
struct PrototypeChanges {
  // The prototypes new to the devices, whole.
  std::span<const Prototype> added;
  // The prototypes updated in part, each id at most once.
  std::span<const UpdatedPrototype> updated;
  // The ids of the prototypes gone.
  std::span<const PrototypeId> removed;
};

// The members of the prototypes' changes, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const PrototypeChanges& changes) {
  const auto& [added, updated, removed] = changes;
  return std::tie(added, updated, removed);
}

// The number of ids of each kind. Every id in use is below its kind's count.
// Ids are dense and reused, so the count is about the number of prims of the
// kind. A device sizes its table of the kind by the count. Each count is
// named as the member of ChangeSet that holds the kind's changes.
struct IdCounts {
  IdCount<PrototypeId> prototypes;
  IdCount<LightId> lights;
  IdCount<MaterialId> materials;
  IdCount<CameraId> cameras;
  IdCount<TextureId> textures;
};

// The members of the id counts, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const IdCounts& ids) {
  const auto& [prototypes, lights, materials, cameras, textures] = ids;
  return std::tie(prototypes, lights, materials, cameras, textures);
}

// What changed since the last commit. A device applies the removals first,
// then the updates and the additions. A removed id is free, and a later
// commit may add it again. Render data refers to prims by id:
//
// - a prototype to its materials;
// - a material or a light to its textures;
// - a dome light to its portals.
//
// Each reference names a prim that the change set adds, or one that a device
// already holds and the change set does not remove.
struct ChangeSet {
  // The id count of each kind once the commit is applied.
  IdCounts ids;
  // The meshes, each a prototype with its instances.
  PrototypeChanges prototypes;
  // The UsdLux lights.
  Changes<Light, LightId> lights;
  // The material networks.
  Changes<MaterialNetwork, MaterialId> materials;
  // The cameras.
  Changes<Camera, CameraId> cameras;
  // The texture files materials and lights read; never updated.
  Changes<Texture, TextureId> textures;
};

// The members of a change set, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const ChangeSet& changes) {
  const auto& [ids, prototypes, lights, materials, cameras, textures] = changes;
  return std::tie(ids, prototypes, lights, materials, cameras, textures);
}

}  // namespace umbra::contract::prim

UMBRA_ASSUME_NONNULL_END
