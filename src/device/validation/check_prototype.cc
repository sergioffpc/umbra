// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the change set check checks a prototype's content, added whole or
// updated in part (src/device/validation/check_prototype.h).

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
#include "umbra/base/math/spaces.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"

namespace umbra::device::validation::internal {
namespace {

// Returns the test of an index that a prim holds: whether it reaches beyond
// the `count` values it indexes.
auto NotBelow(std::size_t count) {
  // NOLINTNEXTLINE(umbra-unit-identity): prim data, as the devices read it.
  return [count](std::uint32_t index) { return index >= count; };
}

// What the primvars of a mesh are counted against.
struct MeshShape {
  // The points of each motion sample. A per-vertex primvar has this many
  // values.
  std::size_t points = 0;
  // The source faces. A per-face primvar has this many values.
  std::size_t faces = 0;
  // The triangles. A per-corner primvar has three indices for each.
  std::size_t triangles = 0;
};

// The values that a primvar at `rate` needs on `shape`. A constant primvar
// may hold an array, so it needs at least that many. Other primvars need
// exactly that many. A per-corner primvar reaches its values through
// indices, so it may hold any number, and needs 0.
std::size_t Needed(contract::prim::PrimvarRate rate, const MeshShape& shape) {
  switch (rate) {
    case contract::prim::PrimvarRate::kConstant:
      return 1;
    case contract::prim::PrimvarRate::kPerFace:
      return shape.faces;
    case contract::prim::PrimvarRate::kPerVertex:
      return shape.points;
    case contract::prim::PrimvarRate::kPerCorner:
      return 0;
  }
  return 0;
}

// Checks the indices of a per-corner primvar of `count` values. There are
// three per triangle, and each names one of its values.
Checked CheckCorners(const contract::prim::Primvar& primvar, std::size_t count,
                     const MeshShape& shape, std::string_view owner) {
  if (primvar.indices.size() != shape.triangles * 3) {
    return Inconsistent(std::format(
        "{}: primvar {} has {} corner indices, for {} triangles", owner,
        primvar.name, primvar.indices.size(), shape.triangles));
  }
  const auto bad = std::ranges::find_if(primvar.indices, NotBelow(count));
  if (bad != primvar.indices.end()) {
    return Inconsistent(std::format("{}: primvar {} indexes value {}, of {}",
                                    owner, primvar.name, *bad, count));
  }
  return {};
}

// Checks the numbers of a primvar, named `what`. They are floats or
// integers, a whole number of values, and aligned.
Checked CheckNumbers(const contract::prim::Primvar& primvar,
                     std::string_view owner, std::string_view what) {
  if (primvar.components == contract::prim::ComponentCount()) {
    return Inconsistent(std::format("{}: {} has no components", owner, what));
  }
  if (!primvar.floats.empty() && !primvar.integers.empty()) {
    return Inconsistent(
        std::format("{}: {} has both floats and integers", owner, what));
  }
  const std::size_t numbers = primvar.floats.size() + primvar.integers.size();
  if (numbers % primvar.components.Value() != 0) {
    return Inconsistent(
        std::format("{}: {} has {} numbers, not a multiple of its {} "
                    "components",
                    owner, what, numbers, primvar.components.Value()));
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
Checked CheckCount(const contract::prim::Primvar& primvar,
                   const MeshShape& shape, std::string_view owner,
                   std::string_view what) {
  const std::size_t count = primvar.Count();
  if (primvar.rate == contract::prim::PrimvarRate::kPerCorner) {
    return CheckCorners(primvar, count, shape, owner);
  }
  if (!primvar.indices.empty()) {
    return Inconsistent(
        std::format("{}: {} has indices, and is not per corner", owner, what));
  }
  const std::size_t needed = Needed(primvar.rate, shape);
  // A constant primvar may be an array, so it holds one value or more.
  const bool matches = primvar.rate == contract::prim::PrimvarRate::kConstant
                           ? count >= needed
                           : count == needed;
  if (!matches) {
    return Inconsistent(std::format("{}: {} has {} values, {} needed", owner,
                                    what, count, needed));
  }
  return {};
}

// Checks a primvar of a mesh of `shape`, or the constant primvar of an
// instance. It checks the numbers, then their count.
Checked CheckPrimvar(const contract::prim::Primvar& primvar,
                     const MeshShape& shape, std::string_view owner) {
  const std::string what = std::format("primvar {}", primvar.name);
  return CheckNumbers(primvar, owner, what).and_then([&] {
    return CheckCount(primvar, shape, owner, what);
  });
}

// Checks each of `primvars`, of a mesh of `shape`.
Checked CheckPrimvars(std::span<const contract::prim::Primvar> primvars,
                      const MeshShape& shape, std::string_view owner) {
  for (const contract::prim::Primvar& primvar : primvars) {
    if (auto checked = CheckPrimvar(primvar, shape, owner);
        !checked.has_value()) {
      return checked;
    }
  }
  return {};
}

// Checks an instance, named `name`. It has a transform per motion sample,
// aligned, and constant primvars.
template <typename Space>
Checked CheckInstance(const contract::prim::Placement<Space>& instance,
                      std::string_view name) {
  if (instance.to_world.empty()) {
    return Inconsistent(std::format("{}: no transform", name));
  }
  if (auto aligned = CheckAligned(instance.to_world, name, "transforms");
      !aligned.has_value()) {
    return aligned;
  }
  for (const contract::prim::Primvar& primvar : instance.primvars) {
    if (primvar.rate != contract::prim::PrimvarRate::kConstant) {
      return Inconsistent(
          std::format("{}: primvar {} is not constant", name, primvar.name));
    }
  }
  // A constant primvar is counted against no mesh: the empty shape.
  return CheckPrimvars(instance.primvars, {}, name);
}

// Checks the points of a prototype. They are one array or more, one per
// motion sample, as long as each other, and aligned.
Checked CheckPoints(const contract::prim::Prototype& prototype,
                    std::string_view owner) {
  if (prototype.points.empty()) {
    return Inconsistent(std::format("{}: no points", owner));
  }
  const std::size_t count = prototype.points.front().size();
  for (const std::span<const contract::prim::Float3> sample :
       prototype.points) {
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

// Checks the triangles of a prototype and their source faces:
//
// - every index names a point;
// - every triangle has a source face;
// - every source face names a polygon of face_vertex_counts;
// - each array is aligned.
//
// The prototype's points must be checked first.
Checked CheckTriangles(const contract::prim::Prototype& prototype,
                       std::string_view owner) {
  const std::size_t points = prototype.points.front().size();
  for (const contract::prim::Triangle& triangle : prototype.triangles) {
    if (std::ranges::any_of(triangle, NotBelow(points))) {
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

// Checks the materials of a prototype of `triangles` triangles. It has one
// material or more, each held. Its triangle materials are none, or one per
// triangle. Each triangle material is an index into its materials.
Checked CheckMaterials(const contract::prim::Prototype& prototype,
                       std::size_t triangles, const Materials& materials,
                       std::string_view owner) {
  if (prototype.materials.empty()) {
    return Inconsistent(std::format("{}: no material", owner));
  }
  for (const contract::prim::MaterialId material : prototype.materials) {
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
  if (std::ranges::any_of(per_triangle, NotBelow(count))) {
    return Inconsistent(
        std::format("{}: a triangle's material not below {}", owner, count));
  }
  return CheckAligned(prototype.materials, owner, "materials").and_then([&] {
    return CheckAligned(per_triangle, owner, "triangle materials");
  });
}

// Checks the normals of a prototype of `shape`. They are three floats, at
// any rate but constant.
Checked CheckNormals(const contract::prim::Primvar& normals,
                     const MeshShape& shape, std::string_view owner) {
  if (normals.rate == contract::prim::PrimvarRate::kConstant ||
      normals.components != contract::prim::ComponentCount(3) ||
      !normals.integers.empty()) {
    return Inconsistent(std::format(
        "{}: its normals are not three floats at a rate but constant", owner));
  }
  return CheckPrimvar(normals, shape, owner);
}

// The shape of a prototype whose points and triangles are given. It is read
// from the first motion sample, which every other sample matches.
MeshShape ShapeOf(const contract::prim::Prototype& prototype) {
  return {
      .points = prototype.points.front().size(),
      .faces = prototype.face_vertex_counts.size(),
      .triangles = prototype.triangles.size(),
  };
}

// Whether `primvar` gives nothing: no number and no index. The normals of an
// update that does not name kPrimvars give nothing.
bool IsEmpty(const contract::prim::Primvar& primvar) {
  return primvar.floats.empty() && primvar.integers.empty() &&
         primvar.indices.empty();
}

// A member of an updated prototype, with the flags that name it.
struct Member {
  // Its name in messages.
  std::string_view name;
  // The flags whose update gives the member: any one of them.
  contract::prim::ChangeFlags flags;
};

// The members of an updated prototype, in the order MemberSizes gives them.
constexpr std::array<Member, 10> kMembers = {
    Member{
        .name = "instances",
        .flags = contract::prim::ChangeFlags::kPlacement,
    },
    Member{
        .name = "points",
        .flags = contract::prim::ChangeFlags::kPoints |
                 contract::prim::ChangeFlags::kTopology,
    },
    Member{
        .name = "triangles",
        .flags = contract::prim::ChangeFlags::kTopology,
    },
    Member{
        .name = "source faces",
        .flags = contract::prim::ChangeFlags::kTopology,
    },
    Member{
        .name = "face vertex counts",
        .flags = contract::prim::ChangeFlags::kTopology,
    },
    Member{.name = "normals", .flags = contract::prim::ChangeFlags::kPrimvars},
    Member{.name = "primvars", .flags = contract::prim::ChangeFlags::kPrimvars},
    Member{
        .name = "materials",
        .flags = contract::prim::ChangeFlags::kMaterials,
    },
    Member{
        .name = "triangle materials",
        .flags = contract::prim::ChangeFlags::kMaterials,
    },
    Member{.name = "emission", .flags = contract::prim::ChangeFlags::kEmission},
};

// How many elements `prototype` gives of each of kMembers, in its order. A
// member not given counts 0. Normals or emission count 1 when given.
std::array<std::size_t, kMembers.size()> MemberSizes(
    const contract::prim::Prototype& prototype) {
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
Checked CheckOnlyNamed(const contract::prim::UpdatedPrototype& updated,
                       std::string_view owner) {
  for (const auto& [member, given] :
       std::views::zip(kMembers, MemberSizes(updated.prototype))) {
    if (given > 0 && !contract::prim::HasAny(updated.changes, member.flags)) {
      return Inconsistent(
          std::format("{}: updated with its {}, which its flags do not name",
                      owner, member.name));
    }
  }
  return {};
}

// Checks the flags of an updated prototype. The flags are not empty.
// kTopology comes with kPrimvars and kMaterials, and not with kPoints:
//
// - New triangles invalidate every primvar and triangle material, which
//   index them. So the primvars and materials must come along.
// - kTopology already gives the points. kPoints would only repeat them.
Checked CheckFlags(contract::prim::ChangeFlags flags, std::string_view owner) {
  if (flags == contract::prim::ChangeFlags::kNone) {
    return Inconsistent(std::format("{}: updated with no change", owner));
  }
  if (!contract::prim::HasAny(flags, contract::prim::ChangeFlags::kTopology)) {
    return {};
  }
  if (contract::prim::HasAny(flags, contract::prim::ChangeFlags::kPoints) ||
      !contract::prim::HasAny(flags, contract::prim::ChangeFlags::kPrimvars) ||
      !contract::prim::HasAny(flags, contract::prim::ChangeFlags::kMaterials)) {
    return Inconsistent(
        std::format("{}: its topology changed, without its primvars and its "
                    "materials, or with its points alone",
                    owner));
  }
  return {};
}

// Checks the points and triangles of an updated prototype against `held`,
// and gives its shape once updated:
//
// - With kTopology, the shape is the update's own, which replaces both.
// - Otherwise it is the held shape. New points must keep its number of
//   points, since its triangles still index them.
std::expected<MeshShape, Error> CheckShape(
    const contract::prim::UpdatedPrototype& updated,
    const PrototypeRecord& held, std::string_view owner) {
  const contract::prim::Prototype& prototype = updated.prototype;
  if (contract::prim::HasAny(updated.changes,
                             contract::prim::ChangeFlags::kTopology)) {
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
  if (contract::prim::HasAny(updated.changes,
                             contract::prim::ChangeFlags::kPoints)) {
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

// Checks the primvars, materials and instances of an updated prototype
// against what the check holds of it. `shape` is its shape once updated. Only
// the members that its flags name are checked. The prototype keeps the
// others, which an earlier change set checked.
Checked CheckUpdatedValues(const contract::prim::UpdatedPrototype& updated,
                           const MeshShape& shape, const PrototypeRecord& held,
                           const Materials& materials, std::string_view owner) {
  const contract::prim::Prototype& prototype = updated.prototype;
  if (contract::prim::HasAny(updated.changes,
                             contract::prim::ChangeFlags::kPrimvars)) {
    if (auto checked =
            CheckNormals(prototype.normals, shape, owner).and_then([&] {
              return CheckPrimvars(prototype.primvars, shape, owner);
            });
        !checked.has_value()) {
      return checked;
    }
  }
  if (contract::prim::HasAny(updated.changes,
                             contract::prim::ChangeFlags::kMaterials)) {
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
  if (contract::prim::HasAny(updated.changes,
                             contract::prim::ChangeFlags::kPlacement)) {
    return CheckInstances<base::math::Object>(prototype.instances, owner);
  }
  return {};
}

}  // namespace

std::string PrototypeName(const contract::prim::Prototype& prototype) {
  return std::format("prototype {} ({})", std::to_underlying(prototype.id),
                     prototype.path);
}

template <typename Space>
Checked CheckInstances(
    std::span<const contract::prim::Placement<Space>> instances,
    std::string_view owner) {
  if (instances.empty()) {
    return Inconsistent(std::format("{}: no instance", owner));
  }
  std::size_t index = 0;
  for (const contract::prim::Placement<Space>& instance : instances) {
    if (auto checked = CheckInstance(
            instance, std::format("{}, instance {}", owner, index++));
        !checked.has_value()) {
      return checked;
    }
  }
  return {};
}

// The placements checked: those of prototypes, and those of lights.
template Checked CheckInstances(
    std::span<const contract::prim::Instance> instances,
    std::string_view owner);
// See the placements of prototypes.
template Checked CheckInstances(
    std::span<const contract::prim::LightInstance> instances,
    std::string_view owner);

Checked CheckPrototype(const contract::prim::Prototype& prototype,
                       const Materials& materials) {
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
        return CheckInstances<base::math::Object>(prototype.instances, owner);
      });
}

Checked CheckUpdate(const contract::prim::UpdatedPrototype& updated,
                    const PrototypeRecord& held, const Materials& materials) {
  const contract::prim::Prototype& prototype = updated.prototype;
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

}  // namespace umbra::device::validation::internal
