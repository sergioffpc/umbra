// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the change set check checks a prototype, added whole or updated in part.
// src/device/validation/check_prototype.h explains the rules.
//
// Both ways end in the same questions: does each array have the right number of
// elements for the mesh? So both first find the shape of the mesh, which is
// three numbers: its points, its source faces and its triangles.
//
// - A prototype added whole gives its own shape.
// - An update of its topology gives a new shape.
// - Any other update keeps the shape in the record.
//
// The primvars and the materials are then counted against that shape.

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

// Makes the test of an index into `count` values: whether the index is past
// their end. The last index that is right is `count` − 1.
auto NotBelow(std::size_t count) {
  // NOLINTNEXTLINE(custom-umbra-unit-identity): prim data, as devices read it.
  return [count](std::uint32_t index) { return index >= count; };
}

// The shape of a mesh: what its primvars and its triangle materials are counted
// against.
struct MeshShape {
  // The number of points of each motion sample. A per-vertex primvar has this
  // many values.
  std::size_t points = 0;
  // The number of source faces. A per-face primvar has this many values.
  std::size_t faces = 0;
  // The number of triangles. A per-corner primvar has three indices for each.
  std::size_t triangles = 0;
};

// How many values a primvar at `rate` needs on `shape`. A constant primvar may
// hold an array, so it needs at least that many. A per-face or a per-vertex one
// needs exactly that many. A per-corner primvar reaches its values through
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

// Checks the numbers of a primvar, named `what`. They are all floats or all
// integers, and aligned. They make a whole number of values: 12 numbers make 4
// values of 3 components, and 8 numbers do not make a whole number of them.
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

// Checks an instance, named `name`. It has at least one transform, and they are
// aligned. Its primvars are constant, since one value holds for the whole
// instance.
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

// Checks the points of a prototype. There is an array of points per motion
// sample, and at least one. Each array gives the same points at another time,
// so all have the same length. Each is aligned.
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

// Checks the materials of a prototype of `triangles` triangles. It has at least
// one material, and each is held. Its triangle materials say which of them each
// triangle has, by position. There are none when every triangle has the first
// material, and otherwise one per triangle.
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

// Checks the normals of a prototype of `shape`: the directions that its surface
// faces (include/umbra/base/math/values.h). Each is three floats. They are
// given at any rate but constant.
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

// A member that an updated prototype may give, with the flags that name it.
struct Member {
  // Its name in messages.
  std::string_view name;
  // The flags whose update gives the member: any one of them.
  contract::prim::ChangeFlags flags;
};

// The members that CheckOnlyNamed looks at, in the order MemberSizes gives
// them. Sidedness is not among them. It always has a value, so an update that
// does not change it cannot leave it empty.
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

// Checks the flags of an updated prototype. There is at least one. kTopology,
// which says that the triangles changed, comes with kPrimvars and kMaterials,
// and without kPoints:
//
// - The primvars and the triangle materials are counted by the triangles. New
//   triangles leave the old ones without a meaning, so new ones must come
//   along.
// - kTopology already gives the points. kPoints says that the points changed
//   and the triangles did not, which contradicts it.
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

// Checks the points and triangles of an updated prototype against `held`, its
// record. It gives the shape of the prototype once updated:
//
// - With kTopology, the update gives new points and new triangles, and they are
//   the shape.
// - Otherwise the shape is the one in the record. New points must be as many as
//   the old, because the triangles that the prototype keeps still name them.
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

// Checks the primvars, materials and instances of an updated prototype. `shape`
// is its shape once updated, and `held` is its record. Only the members that
// its flags name are checked. The prototype keeps the others, which passed when
// an earlier change set gave them.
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
    // The triangle materials that it keeps are as many as the old triangles.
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

// The two kinds of instances: those of prototypes here, and those of lights
// below.
template Checked CheckInstances(
    std::span<const contract::prim::Instance> instances,
    std::string_view owner);
// See the instances of prototypes above.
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
