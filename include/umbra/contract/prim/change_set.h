// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The change set: what the host tells every device about the scene at a commit.
// It lists the prims added, updated and removed since the commit before. This
// file owns what a change set is, and what its change flags say.
//
// Two sides. The host reads the scene. The devices render it, each from a copy
// in its own memory (include/umbra/device/pipeline/device.h). A prim is one
// thing of the scene, such as a mesh, a light or a camera. A commit is the step
// that brings the copies up to date before a frame
// (include/umbra/render/frontend/commit/commit.h).
//
// The problem. In an animation, few prims change from one frame to the next.
// Suppose that a car drives past a thousand trees. Handing every device the
// whole scene for each frame would copy the trees again and again, and rebuild
// the structures that rays are traced through, for nothing.
//
// The solution. The host hands over the difference alone. Each prim in it is
// named by its id, a small number (include/umbra/contract/prim/prim_id.h). Say
// that the car moves, one tree is felled and a lamppost is put up:
//
//   mesh       id    in the change set
//   car        0     updated: its new place alone
//   road       1     -
//   tree       2     removed: its id alone
//   lamppost   3     added: all of it
//
// The road does not change, so the change set does not name it. A device
// applies the change set to its own copy, and the copy then matches the scene
// again. Every device receives the same change set.
//
// How it applies. For each kind of prim, a device drops the prims removed, then
// applies the updates, then adds the new prims
// (include/umbra/device/memory/id_table.h). An id removed is free, and a later
// change set may give it to another prim.
//
// Whole or in part. A light, a material or a camera is small, so an update
// gives all of it. A mesh may have millions of points. So the update of a
// prototype, a mesh with the places it is shown in, gives only the members that
// changed. Its change flags say which, and the device keeps the rest of its
// copy.
//
// The flags also tell a device how much work an update is. Finding what a ray
// meets takes a structure built over the triangles, which is costly to build
// (include/umbra/device/memory/accel_update.h). For the structure of one
// prototype:
//
//   what changed                              the structure
//   its triangles (kTopology)                 is rebuilt
//   its points alone (kPoints)                is refitted, or rebuilt
//   its place, primvars, materials, or        is kept
//   emission (the other flags)
//
// So the car that drives past keeps its structure. Only its transform is new.
//
// Lifetime. A change set is a view. Its spans point into the host copies, the
// scene as the host holds it (include/umbra/render/frontend/scene/host_copy.h),
// and copy nothing. The host copies stay until every device has committed the
// change set (docs/adr/0013-devices-render-from-their-own-memory.md).
//
// A fault in a change set makes the devices render the wrong scene without an
// error. include/umbra/device/validation/change_set_check.h finds such faults.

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

// What changed in an updated prototype: a set of flags. UpdatedPrototype lists
// the members that each flag gives, and the top of this file the work that each
// asks of a device.
class ChangeFlags {
 public:
  // No change. An update never has these flags, since it changes something.
  static const ChangeFlags kNone;
  // Its instances, or their transforms, changed.
  static const ChangeFlags kPlacement;
  // Its points moved, and its triangles join the same points as before. The
  // number of points is the same.
  static const ChangeFlags kPoints;
  // Its topology changed: which points its triangles join. The update gives new
  // points too, so kPoints does not come with it. kPrimvars and kMaterials
  // always do, since their values are counted by the triangles.
  static const ChangeFlags kTopology;
  // Its normals or another primvar changed.
  static const ChangeFlags kPrimvars;
  // Its material, or a material of one of its subsets, changed.
  static const ChangeFlags kMaterials;
  // The light its surface emits changed, or it began or ceased to emit.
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

// An updated prototype, and what changed in it. The update always gives the
// prototype's id and path. Each flag gives these members besides:
//
// - kPlacement: instances;
// - kPoints: points;
// - kTopology: points, triangles, source_faces, face_vertex_counts and
//   sidedness;
// - kPrimvars: normals and primvars;
// - kMaterials: materials and triangle_materials;
// - kEmission: emission, none when it no longer emits.
//
// The members that no flag gives are empty, and the sidedness, which cannot be
// empty, has its default. A device does not read them, and keeps its own.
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

// The same list the other way round: for each member of a Prototype, the flags
// that give it, in the order of its member list
// (include/umbra/contract/prim/members.h). An update gives a member when it has
// any one of the member's flags. So the points come with kPoints or with
// kTopology, and the id with every flag. The change set check goes through the
// members and this table side by side, to update its record of a prototype
// (src/device/validation/check_state.cc).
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

// The prims of one kind added, updated and removed, for the kinds that are
// updated whole: lights, materials and cameras. Textures use it too, and are
// never updated. A texture is added when a material or a light first reads its
// file, and removed when none does.
template <typename View, typename Id>
struct Changes {
  // The prims new to the devices, whole. No device holds their ids yet.
  std::span<const View> added;
  // The prims that take the place of those with the same id, whole. Every
  // device holds each id, and each comes at most once.
  std::span<const View> updated;
  // The ids of the prims gone. Every device holds them, and drops them.
  std::span<const Id> removed;
};

// The members of the changes of one kind, in order (see
// include/umbra/contract/prim/members.h).
template <typename View, typename Id>
[[nodiscard]] auto Members(const Changes<View, Id>& changes) {
  const auto& [added, updated, removed] = changes;
  return std::tie(added, updated, removed);
}

// The prototypes added, updated and removed. It differs from Changes in the
// updates, which give only what changed.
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

// The number of ids of each kind. Every id in use is below its kind's count, so
// a device makes its table of the kind that long. Ids are reused, so the count
// stays close to the number of prims. Each count has the name of the member of
// ChangeSet that holds the changes of its kind.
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

// What changed in the scene since the last commit (see the top of this file).
// Prims refer to one another by id:
//
// - a prototype to its materials;
// - a material or a light to its textures;
// - a dome light to its portals.
//
// Once a device has applied the change set, it holds every prim that another
// one refers to.
struct ChangeSet {
  // The number of ids of each kind, once the change set is applied.
  IdCounts ids;
  // The meshes, each with the instances that place it.
  PrototypeChanges prototypes;
  // The lights, and the portals of the domes.
  Changes<Light, LightId> lights;
  // The material networks.
  Changes<MaterialNetwork, MaterialId> materials;
  // The cameras.
  Changes<Camera, CameraId> cameras;
  // The image files that materials and lights name. None is ever updated.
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
