// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the change set check checks a prototype's content, added whole or
// updated in part: see src/device/check_prototype.h.

#include "check_prototype.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "check_result.h"
#include "check_state.h"
#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"
#include "umbra/math/spaces.h"

namespace umbra::device::internal {
namespace {

// What the primvars of a mesh are counted against.
struct MeshShape {
  // The points of each motion sample: the values of a per-vertex primvar.
  std::size_t points = 0;
  // The source faces: the values of a per-face primvar.
  std::size_t faces = 0;
  // The triangles: a per-corner primvar has three indices for each.
  std::size_t triangles = 0;
};

// The values a primvar at `rate` needs on `shape`: at least that many for a
// constant one, which may hold an array, exactly that many otherwise. A
// per-corner primvar reaches its values through indices, so it may hold any
// number, and needs 0.
std::size_t Needed(PrimvarRate rate, const MeshShape& shape) {
  switch (rate) {
    case PrimvarRate::kConstant:
      return 1;
    case PrimvarRate::kPerFace:
      return shape.faces;
    case PrimvarRate::kPerVertex:
      return shape.points;
    case PrimvarRate::kPerCorner:
      return 0;
  }
  return 0;
}

// Checks the indices of a per-corner primvar of `count` values: three per
// triangle, each naming one of its values.
Checked CheckCorners(const Primvar& primvar, std::size_t count,
                     const MeshShape& shape, std::string_view owner) {
  if (primvar.indices.size() != shape.triangles * 3) {
    return Inconsistent(std::format(
        "{}: primvar {} has {} corner indices, for {} triangles", owner,
        primvar.name, primvar.indices.size(), shape.triangles));
  }
  const auto bad = std::ranges::find_if(
      primvar.indices, [count](std::uint32_t index) { return index >= count; });
  if (bad != primvar.indices.end()) {
    return Inconsistent(std::format("{}: primvar {} indexes value {}, of {}",
                                    owner, primvar.name, *bad, count));
  }
  return {};
}

// Checks the numbers of a primvar, named `what`: floats or integers, a
// whole number of values, aligned.
Checked CheckNumbers(const Primvar& primvar, std::string_view owner,
                     std::string_view what) {
  if (primvar.components == 0) {
    return Inconsistent(std::format("{}: {} has no components", owner, what));
  }
  if (!primvar.floats.empty() && !primvar.integers.empty()) {
    return Inconsistent(
        std::format("{}: {} has both floats and integers", owner, what));
  }
  const std::size_t numbers = primvar.floats.size() + primvar.integers.size();
  if (numbers % primvar.components != 0) {
    return Inconsistent(
        std::format("{}: {} has {} numbers, not a multiple of its {} "
                    "components",
                    owner, what, numbers, primvar.components));
  }
  return CheckAligned(primvar.floats, owner, std::format("{} floats", what))
      .and_then([&] {
        return CheckAligned(primvar.integers, owner,
                            std::format("{} integers", what));
      })
      .and_then([&] {
        return CheckAligned(primvar.indices, owner,
                            std::format("{} indices", what));
      });
}

// Checks that a primvar, named `what`, has as many values as its rate needs
// on `shape`.
Checked CheckCount(const Primvar& primvar, const MeshShape& shape,
                   std::string_view owner, std::string_view what) {
  const std::size_t count = primvar.Count();
  if (primvar.rate == PrimvarRate::kPerCorner) {
    return CheckCorners(primvar, count, shape, owner);
  }
  if (!primvar.indices.empty()) {
    return Inconsistent(
        std::format("{}: {} has indices, and is not per corner", owner, what));
  }
  const std::size_t needed = Needed(primvar.rate, shape);
  // A constant primvar may be an array, so it holds one value or more.
  const bool matches = primvar.rate == PrimvarRate::kConstant ? count >= needed
                                                              : count == needed;
  if (!matches) {
    return Inconsistent(std::format("{}: {} has {} values, {} needed", owner,
                                    what, count, needed));
  }
  return {};
}

// Checks a primvar of a mesh of `shape`, or of an instance, which is
// constant: its numbers, then their count.
Checked CheckPrimvar(const Primvar& primvar, const MeshShape& shape,
                     std::string_view owner) {
  const std::string what = std::format("primvar {}", primvar.name);
  return CheckNumbers(primvar, owner, what).and_then([&] {
    return CheckCount(primvar, shape, owner, what);
  });
}

// Checks each of `primvars`, of a mesh of `shape`.
Checked CheckPrimvars(std::span<const Primvar> primvars, const MeshShape& shape,
                      std::string_view owner) {
  for (const Primvar& primvar : primvars) {
    if (auto checked = CheckPrimvar(primvar, shape, owner);
        !checked.has_value()) {
      return checked;
    }
  }
  return {};
}

// Checks an instance, named `name`: a transform per motion sample, aligned,
// and constant primvars.
template <typename Space>
Checked CheckInstance(const Placement<Space>& instance, std::string_view name) {
  if (instance.to_world.empty()) {
    return Inconsistent(std::format("{}: no transform", name));
  }
  if (auto aligned = CheckAligned(instance.to_world, name, "transforms");
      !aligned.has_value()) {
    return aligned;
  }
  for (const Primvar& primvar : instance.primvars) {
    if (primvar.rate != PrimvarRate::kConstant) {
      return Inconsistent(
          std::format("{}: primvar {} is not constant", name, primvar.name));
    }
  }
  // A constant primvar is counted against no mesh: the empty shape.
  return CheckPrimvars(instance.primvars, {}, name);
}

// Checks the points of a prototype: one array or more, one per motion
// sample, as long as each other, aligned.
Checked CheckPoints(const Prototype& prototype, std::string_view owner) {
  if (prototype.points.empty()) {
    return Inconsistent(std::format("{}: no points", owner));
  }
  const std::size_t count = prototype.points.front().size();
  for (const std::span<const Float3> sample : prototype.points) {
    if (sample.size() != count) {
      return Inconsistent(std::format("{}: motion samples of {} and {} points",
                                      owner, count, sample.size()));
    }
    if (auto aligned = CheckAligned(sample, owner, "points");
        !aligned.has_value()) {
      return aligned;
    }
  }
  return {};
}

// Checks the triangles of a prototype and their source faces: every index
// names a point, every triangle has a source face, every source face names
// a polygon of face_vertex_counts, and each array is aligned. Its points
// must have been checked first.
Checked CheckTriangles(const Prototype& prototype, std::string_view owner) {
  const std::size_t points = prototype.points.front().size();
  for (const Triangle& triangle : prototype.triangles) {
    if (std::ranges::any_of(triangle, [points](std::uint32_t index) {
          return index >= points;
        })) {
      return Inconsistent(std::format(
          "{}: a triangle indexes a point not below {}", owner, points));
    }
  }
  if (prototype.source_faces.size() != prototype.triangles.size()) {
    return Inconsistent(std::format("{}: {} source faces, for {} triangles",
                                    owner, prototype.source_faces.size(),
                                    prototype.triangles.size()));
  }
  const std::size_t faces = prototype.face_vertex_counts.size();
  if (std::ranges::any_of(prototype.source_faces, [faces](std::uint32_t face) {
        return face >= faces;
      })) {
    return Inconsistent(
        std::format("{}: a source face not below {}", owner, faces));
  }
  return CheckAligned(prototype.triangles, owner, "triangles")
      .and_then([&] {
        return CheckAligned(prototype.source_faces, owner, "source faces");
      })
      .and_then([&] {
        return CheckAligned(prototype.face_vertex_counts, owner,
                            "face vertex counts");
      });
}

// Checks the materials of a prototype of `triangles` triangles: one or
// more, each held, and those of its triangles, none or one per triangle,
// each an index into its materials.
Checked CheckMaterials(const Prototype& prototype, std::size_t triangles,
                       const Materials& materials, std::string_view owner) {
  if (prototype.materials.empty()) {
    return Inconsistent(std::format("{}: no material", owner));
  }
  for (const MaterialId material : prototype.materials) {
    if (!materials.Contains(material)) {
      return Inconsistent(std::format("{}: material {} is not held", owner,
                                      std::to_underlying(material)));
    }
  }
  const std::span<const std::uint32_t> per_triangle =
      prototype.triangle_materials;
  if (!per_triangle.empty() && per_triangle.size() != triangles) {
    return Inconsistent(
        std::format("{}: {} triangle materials, for {} triangles", owner,
                    per_triangle.size(), triangles));
  }
  const std::size_t count = prototype.materials.size();
  if (std::ranges::any_of(per_triangle, [count](std::uint32_t index) {
        return index >= count;
      })) {
    return Inconsistent(
        std::format("{}: a triangle's material not below {}", owner, count));
  }
  return CheckAligned(prototype.materials, owner, "materials").and_then([&] {
    return CheckAligned(per_triangle, owner, "triangle materials");
  });
}

// Checks the normals of a prototype of `shape`: three floats at a rate but
// constant.
Checked CheckNormals(const Primvar& normals, const MeshShape& shape,
                     std::string_view owner) {
  if (normals.rate == PrimvarRate::kConstant || normals.components != 3 ||
      !normals.integers.empty()) {
    return Inconsistent(std::format(
        "{}: its normals are not three floats at a rate but constant", owner));
  }
  return CheckPrimvar(normals, shape, owner);
}

// The shape of a prototype whose points and triangles are given, from the
// first motion sample, which every other matches.
MeshShape ShapeOf(const Prototype& prototype) {
  return {
      .points = prototype.points.front().size(),
      .faces = prototype.face_vertex_counts.size(),
      .triangles = prototype.triangles.size(),
  };
}

// Whether `primvar` gives nothing: no number and no index, as the normals
// of an update that does not name kPrimvars.
bool IsEmpty(const Primvar& primvar) {
  return primvar.floats.empty() && primvar.integers.empty() &&
         primvar.indices.empty();
}

// A member of an updated prototype, with the flags that name it.
struct Member {
  // Its name in messages.
  std::string_view name;
  // The flags whose update gives it: any of them.
  ChangeFlags flags;
};

// The members of an updated prototype, in the order MemberSizes gives them.
constexpr std::array<Member, 10> kMembers = {
    Member{.name = "instances", .flags = ChangeFlags::kPlacement},
    Member{
        .name = "points",
        .flags = ChangeFlags::kPoints | ChangeFlags::kTopology,
    },
    Member{.name = "triangles", .flags = ChangeFlags::kTopology},
    Member{.name = "source faces", .flags = ChangeFlags::kTopology},
    Member{.name = "face vertex counts", .flags = ChangeFlags::kTopology},
    Member{.name = "normals", .flags = ChangeFlags::kPrimvars},
    Member{.name = "primvars", .flags = ChangeFlags::kPrimvars},
    Member{.name = "materials", .flags = ChangeFlags::kMaterials},
    Member{.name = "triangle materials", .flags = ChangeFlags::kMaterials},
    Member{.name = "emission", .flags = ChangeFlags::kEmission},
};

// How many elements `prototype` gives of each of kMembers, in its order: 0
// for a member it does not give, 1 for normals or emission when given.
std::array<std::size_t, kMembers.size()> MemberSizes(
    const Prototype& prototype) {
  return {
      prototype.instances.size(),
      prototype.points.size(),
      prototype.triangles.size(),
      prototype.source_faces.size(),
      prototype.face_vertex_counts.size(),
      IsEmpty(prototype.normals) ? 0U : 1U,
      prototype.primvars.size(),
      prototype.materials.size(),
      prototype.triangle_materials.size(),
      prototype.emission.has_value() ? 1U : 0U,
  };
}

// Checks that an updated prototype gives only the members its flags name.
Checked CheckOnlyNamed(const UpdatedPrototype& updated,
                       std::string_view owner) {
  for (const auto& [member, given] :
       std::views::zip(kMembers, MemberSizes(updated.prototype))) {
    if (given > 0 && !HasAny(updated.changes, member.flags)) {
      return Inconsistent(
          std::format("{}: updated with its {}, which its flags do not name",
                      owner, member.name));
    }
  }
  return {};
}

// Checks the flags of an updated prototype: some, kTopology with kPrimvars
// and kMaterials, and not with kPoints. New triangles invalidate every
// primvar and triangle material, which index them, so they must come
// along; and kTopology already gives the points, which kPoints would only
// repeat.
Checked CheckFlags(ChangeFlags flags, std::string_view owner) {
  if (flags == ChangeFlags::kNone) {
    return Inconsistent(std::format("{}: updated with no change", owner));
  }
  if (!HasAny(flags, ChangeFlags::kTopology)) {
    return {};
  }
  if (HasAny(flags, ChangeFlags::kPoints) ||
      !HasAny(flags, ChangeFlags::kPrimvars) ||
      !HasAny(flags, ChangeFlags::kMaterials)) {
    return Inconsistent(
        std::format("{}: its topology changed, without its primvars and its "
                    "materials, or with its points alone",
                    owner));
  }
  return {};
}

// Checks the points and triangles of an updated prototype against `held`,
// and gives its shape once updated: the update's own with kTopology, which
// replaces both; else the held shape, whose number of points new points
// must keep, since its triangles still index them.
std::expected<MeshShape, Error> CheckShape(const UpdatedPrototype& updated,
                                           const PrototypeRecord& held,
                                           std::string_view owner) {
  const Prototype& prototype = updated.prototype;
  if (HasAny(updated.changes, ChangeFlags::kTopology)) {
    if (auto checked = CheckPoints(prototype, owner).and_then([&] {
          return CheckTriangles(prototype, owner);
        });
        !checked.has_value()) {
      return std::unexpected(std::move(checked.error()));
    }
    return ShapeOf(prototype);
  }
  const MeshShape shape{
      .points = held.points,
      .faces = held.faces,
      .triangles = held.triangles,
  };
  if (HasAny(updated.changes, ChangeFlags::kPoints)) {
    if (auto points = CheckPoints(prototype, owner); !points.has_value()) {
      return std::unexpected(std::move(points.error()));
    }
    if (prototype.points.front().size() != held.points) {
      return std::unexpected(Error(
          ErrorCode::kInternal,
          std::format("{}: its points changed from {} to {}, and its "
                      "topology did not",
                      owner, held.points, prototype.points.front().size())));
    }
  }
  return shape;
}

// Checks the primvars, materials and instances of a prototype updated,
// `shape` once updated, against what the check holds of it. Only the
// members its flags name are checked; the others it keeps, and they were
// checked with an earlier change set.
Checked CheckUpdatedValues(const UpdatedPrototype& updated,
                           const MeshShape& shape, const PrototypeRecord& held,
                           const Materials& materials, std::string_view owner) {
  const Prototype& prototype = updated.prototype;
  if (HasAny(updated.changes, ChangeFlags::kPrimvars)) {
    if (auto checked =
            CheckNormals(prototype.normals, shape, owner).and_then([&] {
              return CheckPrimvars(prototype.primvars, shape, owner);
            });
        !checked.has_value()) {
      return checked;
    }
  }
  if (HasAny(updated.changes, ChangeFlags::kMaterials)) {
    if (auto checked =
            CheckMaterials(prototype, shape.triangles, materials, owner);
        !checked.has_value()) {
      return checked;
    }
  } else if (shape.triangles != held.triangles) {
    // Kept triangle materials would count the old triangles.
    return Inconsistent(std::format(
        "{}: its triangles changed, and its materials did not", owner));
  }
  if (HasAny(updated.changes, ChangeFlags::kPlacement)) {
    return CheckInstances<math::Object>(prototype.instances, owner);
  }
  return {};
}

}  // namespace

std::string PrototypeName(const Prototype& prototype) {
  return std::format("prototype {} ({})", std::to_underlying(prototype.id),
                     prototype.path);
}

template <typename Space>
Checked CheckInstances(std::span<const Placement<Space>> instances,
                       std::string_view owner) {
  if (instances.empty()) {
    return Inconsistent(std::format("{}: no instance", owner));
  }
  std::size_t index = 0;
  for (const Placement<Space>& instance : instances) {
    if (auto checked = CheckInstance(
            instance, std::format("{}, instance {}", owner, index++));
        !checked.has_value()) {
      return checked;
    }
  }
  return {};
}

// The placements checked: of prototypes and of lights.
template Checked CheckInstances(std::span<const Instance> instances,
                                std::string_view owner);
// See the placements of prototypes.
template Checked CheckInstances(std::span<const LightInstance> instances,
                                std::string_view owner);

Checked CheckPrototype(const Prototype& prototype, const Materials& materials) {
  const std::string owner = PrototypeName(prototype);
  if (auto points = CheckPoints(prototype, owner); !points.has_value()) {
    return points;
  }
  const MeshShape shape = ShapeOf(prototype);
  return CheckTriangles(prototype, owner)
      .and_then([&] { return CheckNormals(prototype.normals, shape, owner); })
      .and_then([&] { return CheckPrimvars(prototype.primvars, shape, owner); })
      .and_then([&] {
        return CheckMaterials(prototype, shape.triangles, materials, owner);
      })
      .and_then([&] {
        return CheckInstances<math::Object>(prototype.instances, owner);
      });
}

Checked CheckUpdate(const UpdatedPrototype& updated,
                    const PrototypeRecord& held, const Materials& materials) {
  const Prototype& prototype = updated.prototype;
  const std::string owner = PrototypeName(prototype);
  if (prototype.path != held.path) {
    return Inconsistent(
        std::format("{}: updated, and held as {}", owner, held.path));
  }
  if (auto checked = CheckFlags(updated.changes, owner).and_then([&] {
        return CheckOnlyNamed(updated, owner);
      });
      !checked.has_value()) {
    return checked;
  }
  const auto shape = CheckShape(updated, held, owner);
  if (!shape.has_value()) {
    return std::unexpected(shape.error());
  }
  return CheckUpdatedValues(updated, *shape, held, materials, owner);
}

}  // namespace umbra::device::internal
