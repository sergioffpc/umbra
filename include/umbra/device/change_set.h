// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The change set: what the render delegate hands every device at a commit,
// the prims added, updated and removed since the last one, by id
// (docs/adr/0013-devices-render-from-their-own-memory.md). It is a view: its
// spans point into the host copies, which live until every device has
// committed it.
// This file and include/umbra/device/id_table.h own the theory of change
// sets and of how they apply by id.
//
// An interactive render, or an animation, changes a few prims from one
// frame to the next. Handing every device the whole stage again at each
// commit would copy and rebuild everything; the change set hands it only
// the difference. A device keeps its own copy of every prim it was given
// (see include/umbra/device/device.h for why), and applies each change set
// to that copy, so that after each commit its copy equals the prims the
// render delegate holds.
//
// Prims are named by ids, not paths: a dense integer per kind, which the
// render delegate assigns, reuses once freed, and keeps the same on every
// device. Dense ids let a device keep each kind in a table indexed by id
// (see include/umbra/device/id_table.h), and let render data refer to
// another prim, a prototype to its materials say, by a plain integer that
// means the same on every device and in every device's memory.
//
// A prim that changes is either replaced whole, which is how lights,
// materials and cameras update, or, for a prototype, updated in part: its
// change flags name which of its members changed, the change set gives only
// those, and the device keeps the rest of its copy. The flags are also what
// a device decides its work by: new points refit an acceleration structure,
// a new material rebuilds none (see include/umbra/device/accel_update.h).
//
// Each struct of the change set lists its members beside its definition, as
// those of the prims do (see include/umbra/device/members.h).

#ifndef UMBRA_DEVICE_CHANGE_SET_H_
#define UMBRA_DEVICE_CHANGE_SET_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <tuple>

#include "umbra/core/safety.h"
#include "umbra/device/members.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// What changed in an updated prototype, as flags. A device rebuilds or
// refits only what they name. Each flag also names the members of
// UpdatedPrototype the change set gives (see UpdatedPrototype).
class ChangeFlags {
 public:
  // Nothing: never the flags of an update, which changes something.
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
  // The flags as bits, one per flag; six are in use.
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

// Every flag: whatever an update changes, it holds one of them.
inline constexpr ChangeFlags kEveryChange =
    ChangeFlags::kPlacement | ChangeFlags::kPoints | ChangeFlags::kTopology |
    ChangeFlags::kPrimvars | ChangeFlags::kMaterials | ChangeFlags::kEmission;

// A prototype updated, and what changed in it. Its id and its path are
// given, and the members its flags name; the others are empty:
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

// The members of an update, in order (see include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const UpdatedPrototype& update) {
  const auto& [prototype, changes] = update;
  return std::tie(prototype, changes);
}

// The flags that give each member of a Prototype, in the order of its
// member list: an update gives a member when its flags hold any of them,
// as UpdatedPrototype lists them, and every update gives the id and the
// path. Updated applies an update by it, so whoever keeps a whole copy of a
// prototype that is updated in part reads the flags of each member here.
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

// `held`, a whole prototype, with the members `update` gives in place of
// its own: those its flags name (kPrototypeMemberChanges).
[[nodiscard]] inline Prototype Updated(const Prototype& held,
                                       const UpdatedPrototype& update) {
  const auto kept = Members(held);
  const auto given = Members(update.prototype);
  return FromMembers<Prototype>([&](auto index) {
    constexpr std::size_t kIndex = decltype(index)::value;
    return HasAny(update.changes, kPrototypeMemberChanges.at(kIndex))
               ? std::get<kIndex>(given)
               : std::get<kIndex>(kept);
  });
}

// The prims of one kind added, updated and removed. A light, a material or
// a camera is updated whole. A texture is never updated: it is added when a
// material or a light first reads its file, and removed when none does.
template <typename View, typename Id>
struct Changes {
  // The prims new to the devices, whole, each under an id no device holds.
  std::span<const View> added;
  // The prims replaced, whole, each under an id every device holds; each
  // id at most once.
  std::span<const View> updated;
  // The ids of the prims gone, which every device holds and drops.
  std::span<const Id> removed;
};

// The members of the changes of one kind, in order (see
// include/umbra/device/members.h).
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
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const PrototypeChanges& changes) {
  const auto& [added, updated, removed] = changes;
  return std::tie(added, updated, removed);
}

// The number of ids of each kind: every id in use is below it. Since ids are
// dense and reused, it is about the number of prims of the kind, and a
// device sizes its table of the kind by it. One count per kind, each named
// as the member of ChangeSet that holds the kind's changes.
struct IdCounts {
  std::uint32_t prototypes = 0;
  std::uint32_t lights = 0;
  std::uint32_t materials = 0;
  std::uint32_t cameras = 0;
  std::uint32_t textures = 0;
};

// The members of the id counts, in order (see
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const IdCounts& ids) {
  const auto& [prototypes, lights, materials, cameras, textures] = ids;
  return std::tie(prototypes, lights, materials, cameras, textures);
}

// What changed since the last commit. A device applies its removals first,
// then its updates and its additions; an id removed is free, and may be
// added again at a later commit. Render data refers to prims by id (a
// prototype to its materials, a material or a light to its textures, a
// dome light to its portals): each refers to a prim the change set adds,
// or to one a device already holds that it does not remove.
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
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const ChangeSet& changes) {
  const auto& [ids, prototypes, lights, materials, cameras, textures] = changes;
  return std::tie(ids, prototypes, lights, materials, cameras, textures);
}

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_CHANGE_SET_H_
