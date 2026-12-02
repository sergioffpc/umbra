// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the diagnostic device checks each change set against what it holds
// from the commits before, and digests what it holds. A change set gives
// the prims added, updated and removed by id, and applies removals, then
// updates, then additions; see include/umbra/device/change_set.h and
// include/umbra/device/id_table.h.
//
// The device keeps no value of a prim, only a record of it: its path, the
// sizes a later partial update is checked against, its references to other
// prims by id, and a 64-bit FNV-1a digest of each part an update may
// replace. A commit runs in five steps:
//
// 1. Log what the change set holds: a summary at debug level, each prim
//    added at trace level, and each prim updated or removed at debug level,
//    a removed one by the path the device held for it before the commit.
// 2. Copy the state, and apply the ids of every kind to the copy: removals,
//    updates and additions by ApplyIds, then a shrink of each table to its
//    kind's id count. Ids are applied before any content is checked, since
//    a prim may refer to another the same change set adds.
// 3. Check the content of every prim added or updated, and record it into
//    its slot, kind by kind in the order references point: textures, which
//    refer to nothing; cameras; materials and lights, which refer to
//    textures; then prototypes, which refer to materials. An updated
//    prototype is checked against its record: its flags, the members they
//    name, and the sizes it keeps from earlier commits.
// 4. Check every reference the kept prims make: a prototype not updated may
//    read a material this commit removed, and a dome light a portal it
//    removed.
// 5. When every check passes, replace the state with the copy, and log what
//    it holds with its digest; otherwise drop the copy and fail, holding
//    what it held before.
//
// The digest of the state hashes each prim under its path (a texture under
// its file and color space), with its references resolved to the paths of
// the prims they name, and sorts the prims by path first: the ids, which
// the render delegate assigns and reuses as it sees fit, never reach it.

#include "umbra/device/diagnostic_device.h"

#include <Imath/ImathMatrix.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/core/safety.h"
#include "umbra/core/wrapping.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/change_set.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/id_table.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/render_data.h"
#include "umbra/device/transforms.h"

namespace umbra::device {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The result of a check: empty when it passes, else a kInternal error that
// names the prim and the inconsistency.
using Checked = std::expected<void, Error>;
// A 64-bit FNV-1a hash.
using Digest = std::uint64_t;

// A 64-bit FNV-1a hash of what it is given, in order. FNV-1a hashes one byte
// at a time, h ← (h ⊕ byte) · p mod 2⁶⁴, from an offset basis; it is fast,
// and spreads a change of one byte over the whole digest, which is all a
// digest compared for equality needs. It is not cryptographic. Each
// variable-length part is hashed with its length first, so that two
// sequences of parts cannot run into each other and hash alike.
class Hasher {
 public:
  // Hashes the number of `values`, then their bytes: those of a type with
  // no padding.
  template <typename T>
  void Span(std::span<const T> values) {
    static_assert(std::is_trivially_copyable_v<T>);
    Value(values.size());
    Raw(std::as_bytes(values));
  }

  // Hashes the number of `points`, then their components and their
  // padding, which is always zero.
  void Span(std::span<const Float3> points) {
    Value(points.size());
    for (const Float3& point : points) {
      Value(point.value.x);
      Value(point.value.y);
      Value(point.value.z);
      Value(point.padding);
    }
  }

  // Hashes the number of `matrices`, then their elements.
  void Span(std::span<const Imath::M44d> matrices) {
    Value(matrices.size());
    for (const Imath::M44d& matrix : matrices) {
      Value(matrix);
    }
  }

  // Hashes the bytes of `value`, of a type with no padding: padding bytes
  // hold anything, and would make equal values hash apart.
  template <typename T>
  void Value(const T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    Raw(std::as_bytes(std::span<const T, 1>(&value, 1)));
  }

  // Hashes the elements of `matrix`, row by row.
  void Value(const Imath::M44d& matrix) { Value(RowMajor<double>(matrix)); }

  // Hashes the length of `text`, then its characters.
  void Text(std::string_view text) {
    Span(std::span<const char>(text.data(), text.size()));
  }

  // The hash of everything given so far; giving more continues it.
  [[nodiscard]] Digest digest() const { return digest_; }

 private:
  // FNV's 64-bit offset basis: the hash of nothing.
  static constexpr Digest kOffset = 14695981039346656037ULL;
  // FNV's 64-bit prime, 2⁴⁰ + 2⁸ + 0xb3.
  static constexpr Digest kPrime = 1099511628211ULL;

  // Hashes `bytes`, one at a time: xor it in, then multiply by kPrime,
  // wrapping modulo 2⁶⁴.
  void Raw(std::span<const std::byte> bytes) {
    for (const std::byte byte : bytes) {
      digest_ = core::WrappingMul(digest_ ^ static_cast<Digest>(byte), kPrime);
    }
  }

  // The hash so far.
  Digest digest_ = kOffset;
};

// What the device keeps of a prototype: its path, the sizes its updates are
// checked against, its materials, and a digest of each part an update
// replaces.
struct PrototypeRecord {
  // Its prim's path, which an update must repeat.
  std::string path;
  // The points of each motion sample, which an update of its points alone
  // must keep, and its per-vertex primvars must count.
  std::size_t points = 0;
  // Its source faces, which its per-face primvars must count.
  std::size_t faces = 0;
  // Its triangles, which its per-corner primvars and triangle materials
  // must count.
  std::size_t triangles = 0;
  // The ids of its materials, its own first, which must stay held.
  std::vector<MaterialId> materials;
  // The digest of its instances: their transforms and primvars (kPlacement).
  Digest placement = 0;
  // The digest of its points at every motion sample (kPoints, kTopology).
  Digest point_values = 0;
  // The digest of its triangles, source faces, face vertex counts and
  // sidedness (kTopology).
  Digest topology = 0;
  // The digest of its normals and other primvars (kPrimvars).
  Digest primvars = 0;
  // The digest of the material index of each triangle (kMaterials); the
  // materials themselves are resolved by path in the state's digest.
  Digest triangle_materials = 0;
  // The digest of its emission, or of its having none (kEmission).
  Digest emission = 0;
};

// What the device keeps of a light: its path, the index of its shape, its
// texture, a dome's portals, and a digest of the rest.
struct LightRecord {
  // Its prim's path.
  std::string path;
  // The index of its shape's alternative in Light::Shape, which tells a
  // portal from the other shapes.
  std::size_t shape = 0;
  // The texture of a rect or dome light, if it has one.
  std::optional<TextureId> texture;
  // The portals of a dome light, by id; empty for every other light.
  std::vector<LightId> portals;
  // The digest of its instances, shape, emission, IES profile and tilt
  // factors, without its texture and portals, which are references.
  Digest digest = 0;
};

// The index of a portal in Light::Shape: what a dome's portal must hold.
constexpr std::size_t kPortalShape =
    Light::Shape(std::in_place_type<Light::Portal>).index();

// What the device keeps of a material: its path, the textures its
// parameters read in order, and a digest of the rest.
struct MaterialRecord {
  // Its prim's path.
  std::string path;
  // Each texture parameter of its nodes, by id, in the order the digest
  // met them; the digest holds each one's place in this list.
  std::vector<TextureId> textures;
  // The digest of its nodes, parameters, connections and surface output,
  // each texture as its place in `textures`.
  Digest digest = 0;
};

// What the device keeps of a camera: its path, and a digest of the rest.
struct CameraRecord {
  // Its prim's path.
  std::string path;
  // The digest of its projection, transforms, lens and exposure.
  Digest digest = 0;
};

// What the device keeps of a texture: what names it whatever its id, and
// all a texture has besides its id.
struct TextureRecord {
  // The absolute path of its file.
  std::string file;
  // The color space of its texels, by its OpenColorIO name.
  std::string color_space;
};

// The prims of each kind the device holds, by id.
using Prototypes = IdTable<PrototypeRecord, PrototypeId>;
using Lights = IdTable<LightRecord, LightId>;
using Materials = IdTable<MaterialRecord, MaterialId>;
using Cameras = IdTable<CameraRecord, CameraId>;
using Textures = IdTable<TextureRecord, TextureId>;

// The error of an inconsistency of the change set.
std::unexpected<Error> Inconsistent(std::string message) {
  return std::unexpected(Error(ErrorCode::kInternal, std::move(message)));
}

// Whether `numbers` starts at a multiple of kBufferAlignment; an empty array
// starts nowhere.
template <typename T>
bool IsAligned(std::span<const T> numbers) {
  return numbers.empty() ||
         std::bit_cast<std::uintptr_t>(numbers.data()) % kBufferAlignment == 0;
}

// Fails, naming `owner` and `what`, when `numbers` is not aligned.
template <typename T>
Checked CheckAligned(std::span<const T> numbers, std::string_view owner,
                     std::string_view what) {
  if (!IsAligned(numbers)) {
    return Inconsistent(std::format("{}: its {} are not aligned to {} bytes",
                                    owner, what, kBufferAlignment));
  }
  return {};
}

// The error of `error`, an id of `kind`, whose ids are below `count`.
std::unexpected<Error> Inconsistent(const IdError& error, std::string_view kind,
                                    std::uint32_t count) {
  switch (error.fault) {
    case IdFault::kOutOfRange:
      return Inconsistent(std::format(
          "{} {}: its id is not below their count, {}", kind, error.id, count));
    case IdFault::kRemovedNotHeld:
      return Inconsistent(
          std::format("{} {}: removed, and not held", kind, error.id));
    case IdFault::kUpdatedNotHeld:
      return Inconsistent(std::format("{} {}: updated, and not held or removed",
                                      kind, error.id));
    case IdFault::kUpdatedTwice:
      return Inconsistent(std::format("{} {}: updated twice", kind, error.id));
    case IdFault::kAddedHeld:
      return Inconsistent(
          std::format("{} {}: added, and already held", kind, error.id));
    case IdFault::kHeldOutOfRange:
      break;
  }
  return Inconsistent(
      std::format("{} {}: still held, and its id is not below their count, {}",
                  kind, error.id, count));
}

// Applies the ids of `changes` to `table`, then drops the room for the ids
// not below `count`. Fails when an id is not below `count`, an id is
// removed or updated that `table` does not hold, or added that it does, or
// an id not below `count` is still held once they are applied.
template <typename Changes, typename Record, typename Id>
Checked Apply(std::string_view kind, std::uint32_t count,
              const Changes& changes, IdTable<Record, Id>& table) {
  if (auto applied = ApplyIds(changes, count, table).and_then([&] {
        return table.Shrink(count);
      });
      !applied.has_value()) {
    return Inconsistent(applied.error(), kind, count);
  }
  return {};
}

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
Checked CheckInstance(const Instance& instance, std::string_view name) {
  if (instance.object_to_world.empty()) {
    return Inconsistent(std::format("{}: no transform", name));
  }
  if (auto aligned = CheckAligned(instance.object_to_world, name, "transforms");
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

// Checks the placements of `owner`: at least one, each valid.
Checked CheckInstances(std::span<const Instance> instances,
                       std::string_view owner) {
  if (instances.empty()) {
    return Inconsistent(std::format("{}: no instance", owner));
  }
  std::size_t index = 0;
  for (const Instance& instance : instances) {
    if (auto checked = CheckInstance(
            instance, std::format("{}, instance {}", owner, index++));
        !checked.has_value()) {
      return checked;
    }
  }
  return {};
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

// How messages name a prototype, by id and path:
// "prototype 3 (/World/Car/Body)".
std::string PrototypeName(const Prototype& prototype) {
  return std::format("prototype {} ({})", std::to_underlying(prototype.id),
                     prototype.path);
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

// Checks a prototype added, whole, against the materials held once the
// commit's ids are applied: its points first, which the rest is counted
// against, then its triangles, normals, primvars, materials and instances.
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
      .and_then([&] { return CheckInstances(prototype.instances, owner); });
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
// `shape` once updated, against what the device holds of it. Only the
// members its flags name are checked; the others it keeps, and they were
// checked at an earlier commit.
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
    return CheckInstances(prototype.instances, owner);
  }
  return {};
}

// Checks a prototype updated, against what the device holds of it: the
// same path, valid flags, only the members they name, then its shape and
// the values it gives.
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

// Fails, naming `owner`, when `texture` is not held.
Checked CheckTextureHeld(TextureId texture, const Textures& textures,
                         std::string_view owner) {
  if (!textures.Contains(texture)) {
    return Inconsistent(std::format("{}: texture {} is not held", owner,
                                    std::to_underlying(texture)));
  }
  return {};
}

// Checks a parameter of a node: a texture it names is held, and an array
// of numbers is aligned. Other values need no check.
Checked CheckParameter(const Parameter& parameter, const Textures& textures,
                       std::string_view owner) {
  const std::string what = std::format("parameter {}", parameter.name);
  return std::visit(
      [&]<typename T>(const T& value) -> Checked {
        if constexpr (std::is_same_v<T, TextureId>) {
          return CheckTextureHeld(value, textures, owner);
        } else if constexpr (std::is_same_v<T, std::span<const float>> ||
                             std::is_same_v<T, std::span<const std::int32_t>>) {
          return CheckAligned(value, owner, what);
        } else {
          return {};
        }
      },
      parameter.value);
}

// Checks a node, named `name`, of a material of `nodes` nodes: its inputs
// come from nodes of the material, and its textures are held.
Checked CheckNode(const MaterialNode& node, std::size_t nodes,
                  const Textures& textures, std::string_view name) {
  for (const Connection& connection : node.connections) {
    if (connection.node >= nodes) {
      return Inconsistent(std::format("{}: input {} comes from node {}, of {}",
                                      name, connection.input, connection.node,
                                      nodes));
    }
  }
  for (const Parameter& parameter : node.parameters) {
    if (auto checked = CheckParameter(parameter, textures, name);
        !checked.has_value()) {
      return checked;
    }
  }
  return {};
}

// Checks a material added or updated: its surface output and every
// connection come from one of its nodes, and every texture it reads is
// held.
Checked CheckMaterial(const MaterialNetwork& material,
                      const Textures& textures) {
  const std::string owner = std::format(
      "material {} ({})", std::to_underlying(material.id), material.path);
  const std::size_t nodes = material.nodes.size();
  if (material.surface.node >= nodes) {
    return Inconsistent(std::format("{}: its surface is node {}, of {}", owner,
                                    material.surface.node, nodes));
  }
  for (const MaterialNode& node : material.nodes) {
    if (auto checked = CheckNode(node, nodes, textures,
                                 std::format("{}, node {}", owner, node.name));
        !checked.has_value()) {
      return checked;
    }
  }
  return {};
}

// The texture of a light's shape, if any: only a rect and a dome have one.
std::optional<TextureId> TextureOf(const Light::Shape& shape) {
  if (const auto* rect = std::get_if<Light::Rect>(&shape)) {
    return rect->texture;
  }
  if (const auto* dome = std::get_if<Light::Dome>(&shape)) {
    return dome->texture;
  }
  return std::nullopt;
}

// Checks the IES profile of a light, if any: its candelas fill its grid of
// angles, one per vertical angle at each horizontal angle, and its arrays
// are aligned (see src/delegate/ies_profile.h).
Checked CheckIesProfile(const std::optional<IesProfile>& profile,
                        std::string_view owner) {
  if (!profile.has_value()) {
    return {};
  }
  const std::size_t angles =
      profile->vertical_angles.size() * profile->horizontal_angles.size();
  if (profile->candelas.size() != angles) {
    return Inconsistent(
        std::format("{}: its IES profile has {} candelas for {} angles", owner,
                    profile->candelas.size(), angles));
  }
  for (const auto& [numbers, what] : {
           std::pair{profile->vertical_angles, "IES vertical angles"},
           std::pair{profile->horizontal_angles, "IES horizontal angles"},
           std::pair{profile->candelas, "IES candelas"},
       }) {
    if (auto aligned = CheckAligned(numbers, owner, what);
        !aligned.has_value()) {
      return aligned;
    }
  }
  return {};
}

// Checks a light added or updated: its texture held, instances without
// primvars, its IES profile, one tilt factor per instance (see
// src/delegate/ies_tilt.h), and its instances. Its portals are checked by
// CheckHeldPortals once every light is recorded, since the record that
// says a light is a portal may be written after the dome's.
Checked CheckLight(const Light& light, const Textures& textures) {
  const std::string owner =
      std::format("light {} ({})", std::to_underlying(light.id), light.path);
  if (const std::optional<TextureId> texture = TextureOf(light.shape)) {
    if (auto held = CheckTextureHeld(*texture, textures, owner);
        !held.has_value()) {
      return held;
    }
  }
  for (const Instance& instance : light.instances) {
    if (!instance.primvars.empty()) {
      return Inconsistent(std::format("{}: an instance has primvars", owner));
    }
  }
  if (auto checked = CheckIesProfile(light.ies_profile, owner);
      !checked.has_value()) {
    return checked;
  }
  if (light.tilt_factors.size() != light.instances.size()) {
    return Inconsistent(std::format("{}: {} tilt factors for {} instances",
                                    owner, light.tilt_factors.size(),
                                    light.instances.size()));
  }
  if (auto aligned = CheckAligned(light.tilt_factors, owner, "tilt factors");
      !aligned.has_value()) {
    return aligned;
  }
  return CheckInstances(light.instances, owner);
}

// Checks a camera added or updated: a transform per motion sample, at
// least one, aligned.
Checked CheckCamera(const Camera& camera) {
  const std::string owner =
      std::format("camera {} ({})", std::to_underlying(camera.id), camera.path);
  if (camera.camera_to_world.empty()) {
    return Inconsistent(std::format("{}: no transform", owner));
  }
  return CheckAligned(camera.camera_to_world, owner, "transforms");
}

// Checks a texture added: an absolute file, with a color space.
Checked CheckTexture(const Texture& texture) {
  const std::string owner = std::format(
      "texture {} ({})", std::to_underlying(texture.id), texture.file);
  if (!texture.file.starts_with('/')) {
    return Inconsistent(std::format("{}: its file is not absolute", owner));
  }
  if (texture.color_space.empty()) {
    return Inconsistent(std::format("{}: no color space", owner));
  }
  return {};
}

// Hashes a primvar into `hasher`: its name, rate, components and arrays.
void HashPrimvar(const Primvar& primvar, Hasher& hasher) {
  hasher.Text(primvar.name);
  hasher.Value(primvar.rate);
  hasher.Value(primvar.components);
  hasher.Span(primvar.floats);
  hasher.Span(primvar.integers);
  hasher.Span(primvar.indices);
}

// The digest of `instances`: each one's transforms and primvars, in order.
Digest PlacementDigest(std::span<const Instance> instances) {
  Hasher hasher;
  hasher.Value(instances.size());
  for (const Instance& instance : instances) {
    hasher.Span(instance.object_to_world);
    hasher.Value(instance.primvars.size());
    for (const Primvar& primvar : instance.primvars) {
      HashPrimvar(primvar, hasher);
    }
  }
  return hasher.digest();
}

// The digest of a prototype's points, every motion sample in order.
Digest PointsDigest(const Prototype& prototype) {
  Hasher hasher;
  hasher.Value(prototype.points.size());
  for (const std::span<const Float3> sample : prototype.points) {
    hasher.Span(sample);
  }
  return hasher.digest();
}

// The digest of a prototype's topology: its triangles, source faces, face
// vertex counts and sidedness, the members kTopology gives besides points.
Digest TopologyDigest(const Prototype& prototype) {
  Hasher hasher;
  hasher.Span(prototype.triangles);
  hasher.Span(prototype.source_faces);
  hasher.Span(prototype.face_vertex_counts);
  hasher.Value(prototype.sidedness);
  return hasher.digest();
}

// The digest of a prototype's normals and other primvars, the members
// kPrimvars gives.
Digest PrimvarsDigest(const Prototype& prototype) {
  Hasher hasher;
  HashPrimvar(prototype.normals, hasher);
  hasher.Value(prototype.primvars.size());
  for (const Primvar& primvar : prototype.primvars) {
    HashPrimvar(primvar, hasher);
  }
  return hasher.digest();
}

// The digest of the material index of each triangle of a prototype.
Digest TriangleMaterialsDigest(const Prototype& prototype) {
  Hasher hasher;
  hasher.Span(prototype.triangle_materials);
  return hasher.digest();
}

// The digest of a prototype's emission: whether it emits, and if it does,
// its intensity, exposure, normalization, color and color temperature.
Digest EmissionDigest(const std::optional<Emission>& emission) {
  Hasher hasher;
  hasher.Value(emission.has_value());
  if (emission.has_value()) {
    hasher.Value(emission->intensity);
    hasher.Value(emission->exposure);
    hasher.Value(emission->normalization);
    hasher.Value(emission->color.rgb);
    hasher.Value(emission->color_temperature.has_value());
    hasher.Value(emission->color_temperature.value_or(0.0F));
  }
  return hasher.digest();
}

// Applies to `record` the members of `prototype` that `changes` names:
// their sizes and digests, and its materials; the rest of the record is
// kept, as a device keeps the rest of its copy.
void Record(const Prototype& prototype, ChangeFlags changes,
            PrototypeRecord& record) {
  record.path = prototype.path;
  if (HasAny(changes, ChangeFlags::kPlacement)) {
    record.placement = PlacementDigest(prototype.instances);
  }
  if (HasAny(changes, ChangeFlags::kPoints | ChangeFlags::kTopology)) {
    record.points = prototype.points.front().size();
    record.point_values = PointsDigest(prototype);
  }
  if (HasAny(changes, ChangeFlags::kTopology)) {
    record.faces = prototype.face_vertex_counts.size();
    record.triangles = prototype.triangles.size();
    record.topology = TopologyDigest(prototype);
  }
  if (HasAny(changes, ChangeFlags::kPrimvars)) {
    record.primvars = PrimvarsDigest(prototype);
  }
  if (HasAny(changes, ChangeFlags::kMaterials)) {
    record.materials.assign(prototype.materials.begin(),
                            prototype.materials.end());
    record.triangle_materials = TriangleMaterialsDigest(prototype);
  }
  if (HasAny(changes, ChangeFlags::kEmission)) {
    record.emission = EmissionDigest(prototype.emission);
  }
}

// The flags that name every member of a prototype: what a prototype added
// gives. kPoints is left out, since kTopology gives the points.
constexpr ChangeFlags kWhole = ChangeFlags::kPlacement |
                               ChangeFlags::kTopology | ChangeFlags::kPrimvars |
                               ChangeFlags::kMaterials | ChangeFlags::kEmission;

// Hashes `texts`, their count first.
void HashTexts(std::span<const std::string_view> texts, Hasher& hasher) {
  hasher.Value(texts.size());
  for (const std::string_view text : texts) {
    hasher.Text(text);
  }
}

// Hashes a parameter's value, a texture as its place in `textures`, which it
// is appended to. Its alternative's index comes first, so that values of
// two types with the same bytes hash apart. A texture's id is not hashed,
// since ids differ between renders; the state's digest resolves it to its
// file through `textures`.
void HashValue(const ParameterValue& value, std::vector<TextureId>& textures,
               Hasher& hasher) {
  hasher.Value(value.index());
  std::visit(
      [&]<typename T>(const T& held) {
        if constexpr (std::is_same_v<T, TextureId>) {
          hasher.Value(textures.size());
          textures.push_back(held);
        } else if constexpr (std::is_same_v<T, std::string_view>) {
          hasher.Text(held);
        } else if constexpr (std::is_same_v<T, std::span<const std::int32_t>> ||
                             std::is_same_v<T, std::span<const float>>) {
          hasher.Span(held);
        } else if constexpr (std::is_same_v<
                                 T, std::span<const std::string_view>>) {
          HashTexts(held, hasher);
        } else {
          hasher.Value(held);
        }
      },
      value);
}

// The record of a material: its path, its textures in the order its
// parameters name them, and the digest of its network.
MaterialRecord RecordOf(const MaterialNetwork& material) {
  MaterialRecord record{
      .path = std::string(material.path),
      .textures = {},
      .digest = 0,
  };
  Hasher hasher;
  hasher.Value(material.nodes.size());
  for (const MaterialNode& node : material.nodes) {
    hasher.Text(node.name);
    hasher.Value(node.kind);
    hasher.Text(node.shader);
    hasher.Value(node.parameters.size());
    for (const Parameter& parameter : node.parameters) {
      hasher.Text(parameter.name);
      HashValue(parameter.value, record.textures, hasher);
    }
    hasher.Value(node.connections.size());
    for (const Connection& connection : node.connections) {
      hasher.Text(connection.input);
      hasher.Value(connection.node);
      hasher.Text(connection.output);
    }
  }
  hasher.Value(material.surface.node);
  hasher.Text(material.surface.name);
  record.digest = hasher.digest();
  return record;
}

// Hashes the IES profile of a light, if any: its angles, candelas, power
// and normalization.
void HashIesProfile(const std::optional<IesProfile>& profile, Hasher& hasher) {
  hasher.Value(profile.has_value());
  if (!profile.has_value()) {
    return;
  }
  hasher.Span(profile->vertical_angles);
  hasher.Span(profile->horizontal_angles);
  hasher.Span(profile->candelas);
  hasher.Value(profile->power);
  hasher.Value(profile->normalization);
}

// Hashes a light's shape into `hasher`, but its texture and its portals,
// which are references.
void HashShape(const Light::Shape& light_shape, Hasher& hasher) {
  hasher.Value(light_shape.index());
  std::visit(
      [&]<typename T>(const T& shape) {
        if constexpr (std::is_same_v<T, Light::Sphere> ||
                      std::is_same_v<T, Light::Disk>) {
          hasher.Value(shape.radius);
        } else if constexpr (std::is_same_v<T, Light::Rect> ||
                             std::is_same_v<T, Light::Portal>) {
          hasher.Value(shape.width);
          hasher.Value(shape.height);
        } else if constexpr (std::is_same_v<T, Light::Cylinder>) {
          hasher.Value(shape.length);
          hasher.Value(shape.radius);
        } else if constexpr (std::is_same_v<T, Light::Distant>) {
          hasher.Value(shape.angle);
        } else {
          static_assert(std::is_same_v<T, Light::Dome>);
          hasher.Value(shape.format);
          hasher.Value(shape.orientation);
        }
      },
      light_shape);
}

// The portals of a light's shape: a dome's.
std::vector<LightId> PortalsOf(const Light::Shape& shape) {
  const auto* dome = std::get_if<Light::Dome>(&shape);
  return dome == nullptr
             ? std::vector<LightId>()
             : std::vector<LightId>(dome->portals.begin(), dome->portals.end());
}

// The record of a light: its path, shape, references, and the digest of
// its instances combined with that of the rest.
LightRecord RecordOf(const Light& light) {
  LightRecord record{
      .path = std::string(light.path),
      .shape = light.shape.index(),
      .texture = TextureOf(light.shape),
      .portals = PortalsOf(light.shape),
      .digest = 0,
  };
  Hasher hasher;
  HashShape(light.shape, hasher);
  hasher.Value(light.intensity);
  hasher.Value(light.exposure);
  hasher.Value(light.normalization);
  hasher.Value(light.color.rgb);
  hasher.Value(light.color_temperature.has_value());
  hasher.Value(light.color_temperature.value_or(0.0F));
  hasher.Value(light.cone_angle);
  HashIesProfile(light.ies_profile, hasher);
  // Factors of 1 leave the emission as it is: only others are hashed.
  if (std::ranges::any_of(light.tilt_factors,
                          [](float factor) { return factor != 1.0F; })) {
    hasher.Span(light.tilt_factors);
  }
  // Xor joins the digest of its instances, shared with prototypes, to that
  // of the rest.
  record.digest = PlacementDigest(light.instances) ^ hasher.digest();
  return record;
}

// The record of a camera: its path, and the digest of its projection,
// transforms, lens and exposure.
CameraRecord RecordOf(const Camera& camera) {
  Hasher hasher;
  hasher.Value(camera.projection);
  hasher.Span(camera.camera_to_world);
  hasher.Value(camera.focal_length);
  hasher.Value(camera.aperture);
  hasher.Value(camera.aperture_offset);
  hasher.Value(camera.clipping_range);
  hasher.Value(camera.f_stop);
  hasher.Value(camera.focus_distance);
  hasher.Value(camera.exposure_scale);
  return {.path = std::string(camera.path), .digest = hasher.digest()};
}

// The record of a texture: its file and color space, copied.
TextureRecord RecordOf(const Texture& texture) {
  return {
      .file = std::string(texture.file),
      .color_space = std::string(texture.color_space),
  };
}

// "prototype", "light", ... : the kind of `View`, as messages name it.
template <typename View>
constexpr std::string_view KindName() {
  if constexpr (std::is_same_v<View, Light>) {
    return "light";
  } else if constexpr (std::is_same_v<View, MaterialNetwork>) {
    return "material";
  } else if constexpr (std::is_same_v<View, Camera>) {
    return "camera";
  } else {
    static_assert(std::is_same_v<View, Texture>);
    return "texture";
  }
}

// The flags of `changes`, by name: "placement, points".
std::string FlagNames(ChangeFlags changes) {
  struct FlagName {
    ChangeFlags flag;
    std::string_view name;
  };
  static constexpr std::array<FlagName, 6> kNames = {
      FlagName{.flag = ChangeFlags::kPlacement, .name = "placement"},
      FlagName{.flag = ChangeFlags::kPoints, .name = "points"},
      FlagName{.flag = ChangeFlags::kTopology, .name = "topology"},
      FlagName{.flag = ChangeFlags::kPrimvars, .name = "primvars"},
      FlagName{.flag = ChangeFlags::kMaterials, .name = "materials"},
      FlagName{.flag = ChangeFlags::kEmission, .name = "emission"},
  };
  std::string names;
  for (const auto& [flag, name] : kNames) {
    if (HasAny(changes, flag)) {
      names += std::format("{}{}", names.empty() ? "" : ", ", name);
    }
  }
  return names;
}

// "1 camera", "12 prototypes".
std::string Counted(std::size_t count, std::string_view noun) {
  return std::format("{} {}{}", core::FormatCount(count), noun,
                     count == 1 ? "" : "s");
}

// The number of prims `table` holds.
template <typename Record, typename Id>
std::size_t CountHeld(const IdTable<Record, Id>& table) {
  std::size_t count = 0;
  table.ForEach([&count](Id /*id*/, const Record& /*held*/) { ++count; });
  return count;
}

}  // namespace

// What the device holds of every kind: one table per kind, each named as
// the member of ChangeSet that holds the kind's changes, of the records of
// the prims held, by id. Copyable, so that a commit applies to a copy.
struct DiagnosticDevice::State {
  Prototypes prototypes;
  Lights lights;
  Materials materials;
  Cameras cameras;
  Textures textures;
};

namespace {

// The state, by a shorter name for the helpers below.
using State = DiagnosticDevice::State;

// Applies the ids of `changes` to `state`, kind by kind, each against its
// id count; step 2 of a commit. It stops at the first id that does not
// apply.
Checked ApplyAll(const ChangeSet& changes, State& state) {
  return Apply("prototype", changes.ids.prototypes, changes.prototypes,
               state.prototypes)
      .and_then([&] {
        return Apply("light", changes.ids.lights, changes.lights, state.lights);
      })
      .and_then([&] {
        return Apply("material", changes.ids.materials, changes.materials,
                     state.materials);
      })
      .and_then([&] {
        return Apply("camera", changes.ids.cameras, changes.cameras,
                     state.cameras);
      })
      .and_then([&] {
        return Apply("texture", changes.ids.textures, changes.textures,
                     state.textures);
      });
}

// Checks each of `views` with `check`, then records it in `table`, which
// holds its id, replacing the record a prim updated whole had.
template <typename View, typename Record, typename Id, typename Check>
Checked CheckAndRecord(std::span<const View> views, const Check& check,
                       IdTable<Record, Id>& table) {
  for (const View& view : views) {
    if (auto checked = check(view); !checked.has_value()) {
      return checked;
    }
    Record* UMBRA_NULLABLE const held = table.Find(view.id);
    if (held == nullptr) {
      return Inconsistent(std::format("{}: not held once applied",
                                      std::to_underlying(view.id)));
    }
    *held = RecordOf(view);
  }
  return {};
}

// Checks the views of `changes`, added and updated, with `check`, and
// records them in `table`. A texture is never updated.
template <typename View, typename Id, typename Record, typename Check>
Checked CheckKind(const Changes<View, Id>& changes, const Check& check,
                  IdTable<Record, Id>& table) {
  if constexpr (std::is_same_v<View, Texture>) {
    if (!changes.updated.empty()) {
      return Inconsistent(
          std::format("texture {}: updated, and a texture is never updated",
                      std::to_underlying(changes.updated.front().id)));
    }
  }
  return CheckAndRecord(changes.added, check, table).and_then([&] {
    return CheckAndRecord(changes.updated, check, table);
  });
}

// The record of the prototype `prototype` in `state`, which its ids,
// applied, hold: a fresh one for a prototype added. Fails only when the ids
// were not applied, which would be a fault of this file.
std::expected<PrototypeRecord*, Error> RecordFor(const Prototype& prototype,
                                                 State& state) {
  PrototypeRecord* record = state.prototypes.Find(prototype.id);
  if (record == nullptr) {
    return std::unexpected(Error(
        ErrorCode::kInternal,
        std::format("{}: not held once applied", PrototypeName(prototype))));
  }
  return record;
}

// Checks the prototypes of `changes`, and records them in `state`: those
// added whole, those updated against their records, which an update then
// changes only in the members its flags name.
Checked CheckPrototypes(const PrototypeChanges& changes, State& state) {
  for (const Prototype& prototype : changes.added) {
    auto record = CheckPrototype(prototype, state.materials).and_then([&] {
      return RecordFor(prototype, state);
    });
    if (!record.has_value()) {
      return std::unexpected(std::move(record.error()));
    }
    Record(prototype, kWhole, **record);
  }
  for (const UpdatedPrototype& updated : changes.updated) {
    auto held = RecordFor(updated.prototype, state);
    if (!held.has_value()) {
      return std::unexpected(std::move(held.error()));
    }
    if (auto checked = CheckUpdate(updated, **held, state.materials);
        !checked.has_value()) {
      return checked;
    }
    Record(updated.prototype, updated.changes, **held);
  }
  return {};
}

// Checks that `prototype`, at `index`, reads only materials of `materials`.
Checked CheckReadsHeld(const PrototypeRecord& prototype, std::size_t index,
                       const Materials& materials) {
  for (const MaterialId material : prototype.materials) {
    if (!materials.Contains(material)) {
      return Inconsistent(
          std::format("prototype {} ({}): reads material {}, "
                      "not held",
                      index, prototype.path, std::to_underlying(material)));
    }
  }
  return {};
}

// Checks that `light`, at `index`, is guided only by portals of `lights`.
Checked CheckPortalsHeld(const LightRecord& light, std::size_t index,
                         const Lights& lights) {
  for (const LightId portal : light.portals) {
    const LightRecord* held = lights.Find(portal);
    if (held == nullptr || held->shape != kPortalShape) {
      return Inconsistent(
          std::format("light {} ({}): its portal {} is not a portal held",
                      index, light.path, std::to_underlying(portal)));
    }
  }
  return {};
}

// Checks that the dome lights `state` holds are guided only by portals it
// holds: a portal removed must not guide a dome kept.
Checked CheckHeldPortals(const State& state) {
  Checked checked;
  state.lights.ForEach([&](LightId key, const LightRecord& light) {
    checked = checked.and_then([&] {
      return CheckPortalsHeld(light, std::to_underlying(key), state.lights);
    });
  });
  return checked;
}

// Checks that the prototypes `state` holds read only materials it holds: a
// material removed must not be read by one kept.
Checked CheckHeldReferences(const State& state) {
  Checked checked;
  state.prototypes.ForEach([&](PrototypeId key, const PrototypeRecord& held) {
    checked = checked.and_then([&] {
      return CheckReadsHeld(held, std::to_underlying(key), state.materials);
    });
  });
  return checked;
}

// Checks the content of every view of `changes` against `state`, the ids
// held once they are applied, and records it; steps 3 and 4 of a commit.
// Kinds are checked in the order their references point, so that what a
// view refers to is recorded before it.
Checked CheckAll(const ChangeSet& changes, State& state) {
  return CheckKind(changes.textures, CheckTexture, state.textures)
      .and_then([&] {
        return CheckKind(changes.cameras, CheckCamera, state.cameras);
      })
      .and_then([&] {
        return CheckKind(
            changes.materials,
            [&](const MaterialNetwork& material) {
              return CheckMaterial(material, state.textures);
            },
            state.materials);
      })
      .and_then([&] {
        return CheckKind(
            changes.lights,
            [&](const Light& light) {
              return CheckLight(light, state.textures);
            },
            state.lights);
      })
      .and_then([&] { return CheckPrototypes(changes.prototypes, state); })
      .and_then([&] { return CheckHeldReferences(state); })
      .and_then([&] { return CheckHeldPortals(state); });
}

// The key of a texture held, which names it whatever its id: its file and
// color space, joined by a newline; empty when the texture is not held.
std::string TextureKey(const State& state, TextureId texture) {
  const TextureRecord* record = state.textures.Find(texture);
  return record == nullptr ? std::string()
                           : record->file + '\n' + record->color_space;
}

// The path of the material `material` in `state`, which names it whatever
// its id; empty when it is not held.
std::string_view MaterialPath(const State& state, MaterialId material) {
  const MaterialRecord* record = state.materials.Find(material);
  return record == nullptr ? std::string_view() : record->path;
}

// Each prim of `table`, by `key`, with its digest, the references to
// other prims resolved by `resolve`, sorted by key. Sorting by key, a path
// or a texture's file, puts the prims in an order no id affects.
template <typename Record, typename Id, typename Resolve>
std::vector<std::pair<std::string, Digest>> Entries(
    const IdTable<Record, Id>& table, const Resolve& resolve) {
  std::vector<std::pair<std::string, Digest>> entries;
  table.ForEach([&](Id /*id*/, const Record& record) {
    entries.push_back(resolve(record));
  });
  std::ranges::sort(entries);
  return entries;
}

// Hashes `entries`, their count first.
void HashEntries(std::span<const std::pair<std::string, Digest>> entries,
                 Hasher& hasher) {
  hasher.Value(entries.size());
  for (const auto& [key, digest] : entries) {
    hasher.Text(key);
    hasher.Value(digest);
  }
}

// The entry of `record`, its textures resolved by `state` to their keys:
// its path, and its digest with those keys hashed in, in the order of its
// parameters.
std::pair<std::string, Digest> EntryOf(const MaterialRecord& record,
                                       const State& state) {
  Hasher resolved;
  resolved.Value(record.digest);
  for (const TextureId texture : record.textures) {
    resolved.Text(TextureKey(state, texture));
  }
  return {record.path, resolved.digest()};
}

// The entry of a light: its path, and its digest with its texture's key
// and its portals' paths hashed in.
std::pair<std::string, Digest> EntryOf(const LightRecord& record,
                                       const State& state) {
  Hasher resolved;
  resolved.Value(record.digest);
  if (record.texture.has_value()) {
    resolved.Text(TextureKey(state, *record.texture));
  }
  for (const LightId portal : record.portals) {
    const LightRecord* held = state.lights.Find(portal);
    resolved.Text(held == nullptr ? std::string_view() : held->path);
  }
  return {record.path, resolved.digest()};
}

// The entry of a prototype: its path, and the digests of its parts with
// its materials' paths hashed in, in order. Its sizes are already in the
// digests, which hash each array's length.
std::pair<std::string, Digest> EntryOf(const PrototypeRecord& record,
                                       const State& state) {
  Hasher resolved;
  resolved.Value(record.placement);
  resolved.Value(record.point_values);
  resolved.Value(record.topology);
  resolved.Value(record.primvars);
  resolved.Value(record.triangle_materials);
  resolved.Value(record.emission);
  for (const MaterialId material : record.materials) {
    resolved.Text(MaterialPath(state, material));
  }
  return {record.path, resolved.digest()};
}

// A digest of the prims `state` holds, by their paths and texture files,
// whatever their ids: the entries of each kind in turn, each kind sorted by
// key, and each count hashed first so that kinds cannot run into each
// other.
Digest StateDigest(const State& state) {
  Hasher hasher;
  const auto resolve = [&state](const auto& record) {
    return EntryOf(record, state);
  };
  // A texture is all key: its digest adds nothing.
  HashEntries(Entries(state.textures,
                      [](const TextureRecord& record) {
                        return std::pair{
                            record.file + '\n' + record.color_space,
                            Digest{0},
                        };
                      }),
              hasher);
  HashEntries(Entries(state.cameras,
                      [](const CameraRecord& record) {
                        return std::pair{record.path, record.digest};
                      }),
              hasher);
  HashEntries(Entries(state.materials, resolve), hasher);
  HashEntries(Entries(state.lights, resolve), hasher);
  HashEntries(Entries(state.prototypes, resolve), hasher);
  return hasher.digest();
}

// "12 prototypes (2.1M instances, 1.24M triangles, 2 emissive), 14 lights,
// 57 materials, 1 camera, 210 textures".
std::string DescribeAdded(const ChangeSet& changes) {
  std::size_t instances = 0;
  std::size_t triangles = 0;
  std::size_t emissive = 0;
  for (const Prototype& prototype : changes.prototypes.added) {
    instances += prototype.instances.size();
    triangles += prototype.triangles.size();
    emissive += prototype.emission.has_value() ? 1U : 0U;
  }
  return std::format("{} ({}, {}, {} emissive), {}, {}, {}, {}",
                     Counted(changes.prototypes.added.size(), "prototype"),
                     Counted(instances, "instance"),
                     Counted(triangles, "triangle"),
                     core::FormatCount(emissive),
                     Counted(changes.lights.added.size(), "light"),
                     Counted(changes.materials.added.size(), "material"),
                     Counted(changes.cameras.added.size(), "camera"),
                     Counted(changes.textures.added.size(), "texture"));
}

// The number of prims `changes` updates, of every kind.
std::size_t CountUpdated(const ChangeSet& changes) {
  return changes.prototypes.updated.size() + changes.lights.updated.size() +
         changes.materials.updated.size() + changes.cameras.updated.size() +
         changes.textures.updated.size();
}

// The number of prims `changes` removes, of every kind.
std::size_t CountRemoved(const ChangeSet& changes) {
  return changes.prototypes.removed.size() + changes.lights.removed.size() +
         changes.materials.removed.size() + changes.cameras.removed.size() +
         changes.textures.removed.size();
}

// Logs at trace level each prim `changes` adds, by kind, id and path; a
// texture by its file and color space.
void TraceAdded(const ChangeSet& changes) {
  for (const Prototype& prototype : changes.prototypes.added) {
    UMBRA_LOG_TRACE(kDevice, "added prototype {} ({})",
                    std::to_underlying(prototype.id), prototype.path);
  }
  for (const Light& light : changes.lights.added) {
    UMBRA_LOG_TRACE(kDevice, "added light {} ({})",
                    std::to_underlying(light.id), light.path);
  }
  for (const MaterialNetwork& material : changes.materials.added) {
    UMBRA_LOG_TRACE(kDevice, "added material {} ({})",
                    std::to_underlying(material.id), material.path);
  }
  for (const Camera& camera : changes.cameras.added) {
    UMBRA_LOG_TRACE(kDevice, "added camera {} ({})",
                    std::to_underlying(camera.id), camera.path);
  }
  for (const Texture& texture : changes.textures.added) {
    UMBRA_LOG_TRACE(kDevice, "added texture {} ({}, {})",
                    std::to_underlying(texture.id), texture.file,
                    texture.color_space);
  }
}

// Logs at debug each prim of one kind `changes` updates, with its path.
template <typename View, typename Id>
void LogUpdated(const Changes<View, Id>& changes) {
  for (const View& view : changes.updated) {
    UMBRA_LOG_DEBUG(kDevice, "diagnostic: updated {} {} ({})", KindName<View>(),
                    std::to_underlying(view.id), view.path);
  }
}

// The name of a record in the debug log: its file for a texture, its path
// otherwise.
std::string_view NameOf(const TextureRecord& record) { return record.file; }
// See the overload above.
template <typename Record>
std::string_view NameOf(const Record& record) {
  return record.path;
}

// Logs at debug each prim of one kind `changes` removes, with the path
// `held` has for it.
template <typename Id, typename Record>
void LogRemoved(std::string_view kind, std::span<const Id> removed,
                const IdTable<Record, Id>& held) {
  for (const Id removed_id : removed) {
    const Record* record = held.Find(removed_id);
    UMBRA_LOG_DEBUG(kDevice, "diagnostic: removed {} {} ({})", kind,
                    std::to_underlying(removed_id),
                    record == nullptr ? std::string_view() : NameOf(*record));
  }
}

// Logs at debug each prim `changes` updates or removes; `held` is the state
// before the commit.
void LogChanges(const ChangeSet& changes, const State& held) {
  for (const UpdatedPrototype& updated : changes.prototypes.updated) {
    UMBRA_LOG_DEBUG(kDevice, "diagnostic: updated prototype {} ({}): {}",
                    std::to_underlying(updated.prototype.id),
                    updated.prototype.path, FlagNames(updated.changes));
  }
  LogUpdated(changes.lights);
  LogUpdated(changes.materials);
  LogUpdated(changes.cameras);
  LogRemoved("prototype", changes.prototypes.removed, held.prototypes);
  LogRemoved("light", changes.lights.removed, held.lights);
  LogRemoved("material", changes.materials.removed, held.materials);
  LogRemoved("camera", changes.cameras.removed, held.cameras);
  LogRemoved("texture", changes.textures.removed, held.textures);
}

}  // namespace

DiagnosticDevice::DiagnosticDevice() : state_(std::make_unique<State>()) {}

DiagnosticDevice::~DiagnosticDevice() = default;

std::string_view DiagnosticDevice::name() const { return "diagnostic"; }

bool DiagnosticDevice::IsRenderer() const { return false; }

bool DiagnosticDevice::CanCopyOnRequest() const { return false; }

std::expected<void, Error> DiagnosticDevice::Commit(const ChangeSet& changes) {
  // Step 1: log what it received, removals by the paths held before.
  ++commits_;
  UMBRA_LOG_DEBUG(kDevice,
                  "diagnostic: commit {}: {} added, {} updated, {} removed",
                  commits_, DescribeAdded(changes), CountUpdated(changes),
                  CountRemoved(changes));
  TraceAdded(changes);
  LogChanges(changes, *state_);
  // Steps 2 to 4 run on a copy, so that a failure leaves state_ as it was.
  auto state = std::make_unique<State>(*state_);
  if (auto checked = ApplyAll(changes, *state).and_then([&] {
        return CheckAll(changes, *state);
      });
      !checked.has_value()) {
    return checked;
  }
  // Step 5: the change set is consistent; keep what it applied.
  state_ = std::move(state);
  UMBRA_LOG_DEBUG(
      kDevice,
      "diagnostic: commit {} is consistent; it holds {}, {}, {}, {}, {} "
      "(state {:016x})",
      commits_, Counted(CountHeld(state_->prototypes), "prototype"),
      Counted(CountHeld(state_->lights), "light"),
      Counted(CountHeld(state_->materials), "material"),
      Counted(CountHeld(state_->cameras), "camera"),
      Counted(CountHeld(state_->textures), "texture"), StateDigest(*state_));
  return {};
}

std::expected<void, Error> DiagnosticDevice::Render(
    const FrameParameters& /*frame*/, PassCounter& /*passes*/,
    HostFilm& /*film*/, BatchLog& /*batches*/) {
  return {};
}

}  // namespace umbra::device
