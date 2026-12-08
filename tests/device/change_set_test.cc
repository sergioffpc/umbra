// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how an update in part applies to a whole prototype (see
// include/umbra/device/change_set.h): kPrototypeMemberChanges, which the
// change set check and whoever keeps a whole copy of a prototype read, has
// the members the update's flags name taken from the update, and every
// other member of the prototype held kept. A member taken that no flag names
// would replace what a device holds with the update's empty value, and a member
// a flag names but not taken would leave a device rendering the old geometry;
// either way the device would render another stage than the render delegate
// holds.
//
// Each test updates a prototype whose every member is told apart from the
// update's (arrays by where their elements lie, the rest by value) with one
// flag, and checks which members came from the update against the list
// UpdatedPrototype documents for that flag.

#include "umbra/device/change_set.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>

#include "umbra/device/members.h"
#include "umbra/device/render_data.h"

namespace umbra::device {
namespace {

// The arrays one prototype's members view, apart from another's.
struct Arrays {
  std::array<Float3, 3> points{};
  std::array<std::span<const Float3>, 1> samples = {points};
  std::array<Triangle, 1> triangles{};
  std::array<std::uint32_t, 1> source_faces{};
  std::array<std::uint32_t, 1> face_vertex_counts{3};
  std::array<Primvar, 1> primvars{};
  std::array<MaterialId, 1> materials{};
  std::array<std::uint32_t, 1> triangle_materials{};
  std::array<Instance, 1> instances{};
};

// A prototype whose arrays are those of `arrays`, whose normals are named
// `normals`, and which is `sidedness` and emits `emission`.
Prototype PrototypeOf(const Arrays& arrays, std::string_view normals,
                      Sidedness sidedness, std::optional<Emission> emission) {
  return {
      .id = PrototypeId{4},
      .path = "/World/mesh",
      .points = arrays.samples,
      .triangles = arrays.triangles,
      .source_faces = arrays.source_faces,
      .face_vertex_counts = arrays.face_vertex_counts,
      .normals = {.name = normals,
                  .rate = PrimvarRate::kPerVertex,
                  .components = 3,
                  .floats = {},
                  .integers = {},
                  .indices = {}},
      .primvars = arrays.primvars,
      .sidedness = sidedness,
      .materials = arrays.materials,
      .triangle_materials = arrays.triangle_materials,
      .instances = arrays.instances,
      .emission = emission,
  };
}

// The members of `updated` that hold what `given` holds rather than what
// the prototype held: arrays that view given's elements, and values equal
// to given's, which differ from the held ones.
std::set<std::string_view> FromUpdate(const Prototype& updated,
                                      const Prototype& given) {
  std::set<std::string_view> taken;
  const auto take = [&taken](bool from_update, std::string_view member) {
    if (from_update) {
      taken.insert(member);
    }
  };
  take(updated.points.data() == given.points.data(), "points");
  take(updated.triangles.data() == given.triangles.data(), "triangles");
  take(updated.source_faces.data() == given.source_faces.data(),
       "source_faces");
  take(updated.face_vertex_counts.data() == given.face_vertex_counts.data(),
       "face_vertex_counts");
  take(updated.normals.name == given.normals.name, "normals");
  take(updated.primvars.data() == given.primvars.data(), "primvars");
  take(updated.sidedness == given.sidedness, "sidedness");
  take(updated.materials.data() == given.materials.data(), "materials");
  take(updated.triangle_materials.data() == given.triangle_materials.data(),
       "triangle_materials");
  take(updated.instances.data() == given.instances.data(), "instances");
  take(updated.emission.has_value() == given.emission.has_value(), "emission");
  return taken;
}

// `held`, a whole prototype, with the members `update` gives in place of
// its own: those whose entry of kPrototypeMemberChanges its flags hold, as
// whoever keeps a whole copy applies an update in part.
Prototype Updated(const Prototype& held, const UpdatedPrototype& update) {
  const auto kept = Members(held);
  const auto given = Members(update.prototype);
  return [&]<std::size_t... kIndex>(std::index_sequence<kIndex...>) {
    return Prototype{(HasAny(update.changes, kPrototypeMemberChanges.at(kIndex))
                          ? std::get<kIndex>(given)
                          : std::get<kIndex>(kept))...};
  }(std::make_index_sequence<kMemberCount<Prototype>>());
}

// The members Updated takes from an update of `flags` of a prototype held.
std::set<std::string_view> TakenBy(ChangeFlags flags) {
  const Arrays held_arrays;
  const Arrays given_arrays;
  const Prototype held = PrototypeOf(held_arrays, "held normals",
                                     Sidedness::kSingleSided, std::nullopt);
  const Prototype given = PrototypeOf(given_arrays, "given normals",
                                      Sidedness::kDoubleSided, Emission{});
  const Prototype updated =
      Updated(held, {.prototype = given, .changes = flags});
  EXPECT_EQ(updated.id, given.id);
  EXPECT_EQ(updated.path, given.path);
  return FromUpdate(updated, given);
}

TEST(UpdatedTest, APlacementTakesTheInstances) {
  EXPECT_EQ(TakenBy(ChangeFlags::kPlacement),
            std::set<std::string_view>({"instances"}));
}

TEST(UpdatedTest, PointsTakeThePoints) {
  EXPECT_EQ(TakenBy(ChangeFlags::kPoints),
            std::set<std::string_view>({"points"}));
}

TEST(UpdatedTest, ATopologyTakesThePointsTheTrianglesTheirFacesAndSidedness) {
  EXPECT_EQ(TakenBy(ChangeFlags::kTopology),
            std::set<std::string_view>({"points", "triangles", "source_faces",
                                        "face_vertex_counts", "sidedness"}));
}

TEST(UpdatedTest, PrimvarsTakeTheNormalsAndThePrimvars) {
  EXPECT_EQ(TakenBy(ChangeFlags::kPrimvars),
            std::set<std::string_view>({"normals", "primvars"}));
}

TEST(UpdatedTest, MaterialsTakeTheMaterialsAndThoseOfTheTriangles) {
  EXPECT_EQ(TakenBy(ChangeFlags::kMaterials),
            std::set<std::string_view>({"materials", "triangle_materials"}));
}

TEST(UpdatedTest, AnEmissionTakesTheEmission) {
  EXPECT_EQ(TakenBy(ChangeFlags::kEmission),
            std::set<std::string_view>({"emission"}));
}

TEST(UpdatedTest, FlagsTogetherTakeWhatEachTakes) {
  EXPECT_EQ(TakenBy(ChangeFlags::kPlacement | ChangeFlags::kEmission),
            std::set<std::string_view>({"instances", "emission"}));
}

}  // namespace
}  // namespace umbra::device
