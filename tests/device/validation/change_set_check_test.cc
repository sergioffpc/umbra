// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the change set check, which finds a wrong change set before any
// device commits it (include/umbra/device/validation/change_set_check.h).
//
// The check can go wrong in two ways. It can pass a change set that is wrong,
// or fail one that is right. So the tests give it both:
//
// - Valid prims of each kind pass, and so do valid updates.
// - For each rule, a test takes a valid change set, and breaks that rule and no
//   other. The check must fail with the message of that rule. The rule is thus
//   what made it fail.
//
// The tests break the rules of these prims:
//
// - a square mesh, with its points, triangles, source faces, normals, primvars
//   of every rate, materials and instances, and with its updates;
// - materials and their nodes;
// - textures and cameras;
// - materials and lights that lose a texture that they read;
// - lights, with their IES profiles, tilt factors and portals.
//
// Two more properties are tested:
//
// - A change set that fails leaves no trace. The check then holds what it held
//   before.
// - The digest of what the check holds depends on the prims and their values,
//   and never on their ids. So the digests of two renders of one scene are
//   equal, whatever ids the render delegate gave out.

#include "umbra/device/validation/change_set_check.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "diagnostics_capture.h"
#include "faulty_change_sets.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"

namespace umbra::device::validation {
namespace {

// One camera-to-world transform, the identity. It is aligned to
// kBufferAlignment, as every numeric array of a change set must be.
struct alignas(contract::prim::kBufferAlignment) Transforms {
  std::array<base::math::Transformd<base::math::Camera, base::math::World>, 1>
      matrices{};
};

// The transforms that every camera of these tests views.
const Transforms kTransforms;

// A length of a camera or a light, as render data holds it.
using Meters = base::quantity::Meters<double>;
// The sun's angular diameter.
constexpr base::quantity::Radians<double> kSunDiameter =
    base::quantity::ToRadians(base::quantity::Degrees<double>(0.53));

// A camera at `path`, under `id`, of focal length `focal_length`.
contract::prim::Camera CameraAt(contract::prim::CameraId id,
                                std::string_view path, Meters focal_length) {
  return {
      .id = id,
      .path = path,
      .camera_to_world = kTransforms.matrices,
      .focal_length = focal_length,
  };
}

// A change set that adds `cameras`, with `count` camera ids.
contract::prim::ChangeSet Adding(
    std::span<const contract::prim::Camera> cameras, std::uint32_t count) {
  contract::prim::ChangeSet changes;
  changes.ids.cameras =
      contract::prim::IdCount<contract::prim::CameraId>(count);
  changes.cameras.added = cameras;
  return changes;
}

// The first two words of `message`: the kind and the id of the prim it
// names, such as "prototype 0".
std::string_view PrimNamed(std::string_view message) {
  return message.substr(0, message.find(' ', message.find(' ') + 1));
}

// An id that does not apply fails the check. Each change set of
// tests/device/validation/faulty_change_sets.h fails a fresh check with
// kInternal, and the message names the prim at fault.
TEST(ChangeSetCheckTest, FailsAChangeSetWhoseIdsDoNotApply) {
  for (const testing::FaultyChangeSet& faulty : testing::kFaultyChangeSets) {
    SCOPED_TRACE(faulty.name);
    ChangeSetCheck check;
    const auto checked = check.Check(faulty.changes);
    ASSERT_FALSE(checked.has_value());
    EXPECT_EQ(checked.error().code(), base::core::ErrorCode::kInternal);
    EXPECT_TRUE(
        checked.error().message().starts_with(PrimNamed(faulty.message)))
        << checked.error().message();
  }
}

// A material reads only held textures. A material whose node reads texture 0,
// which no change set added, fails.
TEST(ChangeSetCheckTest, FailsAMaterialThatReadsATextureNotHeld) {
  const std::array<contract::prim::Parameter, 1> parameters = {
      contract::prim::Parameter{.name = "file",
                                .value = contract::prim::TextureId{0}},
  };
  const std::array<contract::prim::MaterialNode, 1> nodes = {
      contract::prim::MaterialNode{
          .name = "image",
          .kind = contract::prim::ShaderKind::kMaterialX,
          .shader = "ND_image_color3",
          .parameters = parameters,
          .connections = {},
      },
  };
  const std::array<contract::prim::MaterialNetwork, 1> materials = {
      contract::prim::MaterialNetwork{
          .id = contract::prim::MaterialId{0},
          .path = "/Looks/wood",
          .nodes = nodes,
          .surface = {.node = contract::prim::NodeIndex(0), .name = "out"},
      },
  };
  contract::prim::ChangeSet changes;
  changes.ids.materials =
      contract::prim::IdCount<contract::prim::MaterialId>(1);
  changes.ids.textures = contract::prim::IdCount<contract::prim::TextureId>(1);
  changes.materials.added = materials;
  ChangeSetCheck check;
  const auto checked = check.Check(changes);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code(), base::core::ErrorCode::kInternal);
  EXPECT_EQ(checked.error().message(),
            "material 0 (/Looks/wood), node image: texture 0 is not held");
}

// A change set that fails leaves the check holding what it held. The digest
// is unchanged, and a change set that applies to what it held then passes.
TEST(ChangeSetCheckTest, HoldsWhatItHeldBeforeAChangeSetThatFails) {
  ChangeSetCheck check;
  const std::array<contract::prim::Camera, 1> first = {
      CameraAt(contract::prim::CameraId{0}, "/cam", Meters(0.05))};
  ASSERT_TRUE(check.Check(Adding(first, 1)).has_value());
  const std::uint64_t held = check.HeldDigest();
  // Camera 0 is held, so adding it again does not apply.
  const std::array<contract::prim::Camera, 1> again = {
      CameraAt(contract::prim::CameraId{0}, "/other", Meters(0.05))};
  ASSERT_FALSE(check.Check(Adding(again, 1)).has_value());
  EXPECT_EQ(check.HeldDigest(), held);
  contract::prim::ChangeSet update;
  update.ids.cameras = contract::prim::IdCount<contract::prim::CameraId>(1);
  const std::array<contract::prim::Camera, 1> updated = {
      CameraAt(contract::prim::CameraId{0}, "/cam", Meters(0.035))};
  update.cameras.updated = updated;
  EXPECT_TRUE(check.Check(update).has_value());
  EXPECT_NE(check.HeldDigest(), held);
}

// The digest depends on the prims, and not on their ids. Two checks get the
// same two cameras, with the ids swapped, and give the same digest. A third
// check gets a camera of another focal length, and gives another digest.
TEST(ChangeSetCheckTest, DigestsThePrimsWhateverTheirIds) {
  const std::array<contract::prim::Camera, 2> ordered = {
      CameraAt(contract::prim::CameraId{0}, "/a", Meters(0.05)),
      CameraAt(contract::prim::CameraId{1}, "/b", Meters(0.035)),
  };
  const std::array<contract::prim::Camera, 2> swapped = {
      CameraAt(contract::prim::CameraId{1}, "/a", Meters(0.05)),
      CameraAt(contract::prim::CameraId{0}, "/b", Meters(0.035)),
  };
  const std::array<contract::prim::Camera, 2> refocused = {
      CameraAt(contract::prim::CameraId{0}, "/a", Meters(0.05)),
      CameraAt(contract::prim::CameraId{1}, "/b", Meters(0.085)),
  };
  ChangeSetCheck first;
  ChangeSetCheck second;
  ChangeSetCheck third;
  ASSERT_TRUE(first.Check(Adding(ordered, 2)).has_value());
  ASSERT_TRUE(second.Check(Adding(swapped, 2)).has_value());
  ASSERT_TRUE(third.Check(Adding(refocused, 2)).has_value());
  EXPECT_EQ(first.HeldDigest(), second.HeldDigest());
  EXPECT_NE(first.HeldDigest(), third.HeldDigest());
}

// Expects `checked` to have failed with kInternal and `message`.
void ExpectInconsistent(const std::expected<void, base::core::Error>& checked,
                        std::string_view message) {
  ASSERT_FALSE(checked.has_value()) << "expected: " << message;
  EXPECT_EQ(checked.error().code(), base::core::ErrorCode::kInternal);
  EXPECT_EQ(checked.error().message(), message);
}

// Expects `checked` to have passed, or shows the inconsistency it found.
void ExpectPassed(const std::expected<void, base::core::Error>& checked) {
  EXPECT_TRUE(checked.has_value()) << checked.error().message();
}

// A primvar named `name`, at `rate`, of `components` numbers per value. It
// holds `floats` or `integers`, and `indices` when it is per corner.
contract::prim::Primvar PrimvarOf(std::string_view name,
                                  contract::prim::PrimvarRate rate,
                                  std::uint32_t components,
                                  std::span<const float> floats = {},
                                  std::span<const std::int32_t> integers = {},
                                  std::span<const std::uint32_t> indices = {}) {
  return {
      .name = name,
      .rate = rate,
      .components = contract::prim::ComponentCount(components),
      .floats = floats,
      .integers = integers,
      .indices = indices,
  };
}

// A node of one MaterialX surface shader, which reads nothing.
const std::array<contract::prim::MaterialNode, 1> kSurfaceNode = {
    contract::prim::MaterialNode{
        .name = "surface",
        .kind = contract::prim::ShaderKind::kMaterialX,
        .shader = "ND_standard_surface_surfaceshader",
        .parameters = {},
        .connections = {},
    },
};

// The material `id` at `path`. Its surface is the first of `nodes`.
contract::prim::MaterialNetwork MaterialAt(
    contract::prim::MaterialId id, std::string_view path,
    std::span<const contract::prim::MaterialNode> nodes = kSurfaceNode) {
  return {
      .id = id,
      .path = path,
      .nodes = nodes,
      .surface = {.node = contract::prim::NodeIndex(0), .name = "out"},
  };
}

// The arrays of a quad, a polygon of four points, and the views that a
// prototype makes of them. The quad is a square, cut into two triangles.
// src/device/validation/check_prototype.h draws it. Each array is aligned to
// kBufferAlignment, as a change set's must be.
struct Quad {
  alignas(contract::prim::kBufferAlignment)
      std::array<contract::prim::Float3, 4> points = {{
          {.value = {0.0F, 0.0F, 0.0F}},
          {.value = {1.0F, 0.0F, 0.0F}},
          {.value = {1.0F, 1.0F, 0.0F}},
          {.value = {0.0F, 1.0F, 0.0F}},
      }};
  // Three points, a number of points other than the quad's.
  alignas(contract::prim::kBufferAlignment)
      std::array<contract::prim::Float3, 3> three_points{};
  // The two triangles, both wound counterclockwise seen from +Z.
  alignas(contract::prim::kBufferAlignment)
      std::array<contract::prim::Triangle, 2> triangles = {{
          {0, 1, 2},
          {0, 2, 3},
      }};
  // Both triangles come from polygon 0.
  alignas(contract::prim::kBufferAlignment)
      std::array<std::uint32_t, 2> source_faces = {0, 0};
  // The one polygon, of four vertices.
  alignas(contract::prim::kBufferAlignment)
      std::array<std::uint32_t, 1> face_vertex_counts = {4};
  // One normal per point, up the Z axis.
  alignas(contract::prim::kBufferAlignment) std::array<float, 12> normals = {
      0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 1.0F};
  // Numbers for the primvars the tests make.
  alignas(contract::prim::kBufferAlignment) std::array<float, 8> floats{};
  alignas(
      contract::prim::kBufferAlignment) std::array<std::int32_t, 4> integers{};
  // Three indices per triangle, of a per-corner primvar.
  alignas(contract::prim::kBufferAlignment)
      std::array<std::uint32_t, 6> corners = {0, 1, 2, 0, 2, 3};
  // Material 0, which the check holds from SetUp.
  alignas(contract::prim::kBufferAlignment)
      std::array<contract::prim::MaterialId, 1> materials = {
          contract::prim::MaterialId{0}};
  // Each triangle's material: the first of materials.
  alignas(contract::prim::kBufferAlignment)
      std::array<std::uint32_t, 2> triangle_materials = {0, 0};
  // One transform, the identity.
  alignas(contract::prim::kBufferAlignment)
      std::array<base::math::Transformd<base::math::Object, base::math::World>,
                 1> transforms{};
  // The one motion sample of the points.
  std::array<std::span<const contract::prim::Float3>, 1> samples{};
  // Two motion samples, of four and of three points.
  std::array<std::span<const contract::prim::Float3>, 2> uneven_samples{};
  // The one instance, at the identity.
  std::array<contract::prim::Instance, 1> instances{};
};

// Tests of the prims a change set adds or updates. The check starts with
// material 0 held, and material 1 not held. So the quad may read material 0,
// and a test that needs a missing material uses material 1.
class PrimCheckTest : public ::testing::Test {
 protected:
  void SetUp() override {
    quad_.samples = {quad_.points};
    quad_.uneven_samples = {quad_.points, quad_.three_points};
    quad_.instances = {
        contract::prim::Instance{.to_world = quad_.transforms, .primvars = {}}};
    const std::array<contract::prim::MaterialNetwork, 1> materials = {
        MaterialAt(contract::prim::MaterialId{0}, "/Looks/grey")};
    contract::prim::ChangeSet changes;
    changes.ids.materials =
        contract::prim::IdCount<contract::prim::MaterialId>(2);
    changes.materials.added = materials;
    ExpectPassed(check_.Check(changes));
  }

  // The quad at /quad, as prototype 0. Every check passes it.
  [[nodiscard]] contract::prim::Prototype QuadPrototype() const {
    return {
        .id = contract::prim::PrototypeId{0},
        .path = "/quad",
        .points = quad_.samples,
        .triangles = quad_.triangles,
        .source_faces = quad_.source_faces,
        .face_vertex_counts = quad_.face_vertex_counts,
        .normals =
            {
                .name = "normals",
                .rate = contract::prim::PrimvarRate::kPerVertex,
                .components = contract::prim::ComponentCount(3),
                .floats = quad_.normals,
                .integers = {},
                .indices = {},
            },
        .primvars = {},
        .sidedness = contract::prim::Sidedness::kSingleSided,
        .materials = quad_.materials,
        .triangle_materials = quad_.triangle_materials,
        .instances = quad_.instances,
        .emission = std::nullopt,
    };
  }

  // Checks a change set that adds `prototype`, under the one prototype id.
  [[nodiscard]] std::expected<void, base::core::Error> Add(
      const contract::prim::Prototype& prototype) {
    const std::array<contract::prim::Prototype, 1> added = {prototype};
    contract::prim::ChangeSet changes;
    changes.ids.prototypes =
        contract::prim::IdCount<contract::prim::PrototypeId>(1);
    changes.ids.materials =
        contract::prim::IdCount<contract::prim::MaterialId>(2);
    changes.prototypes.added = added;
    return check_.Check(changes);
  }

  // Checks a change set that adds the quad, with `primvar` as its primvar.
  [[nodiscard]] std::expected<void, base::core::Error> AddWith(
      const contract::prim::Primvar& primvar) {
    const std::array<contract::prim::Primvar, 1> primvars = {primvar};
    contract::prim::Prototype prototype = QuadPrototype();
    prototype.primvars = primvars;
    return Add(prototype);
  }

  // Checks a change set that updates prototype 0 with `prototype`. `flags`
  // names what changed.
  [[nodiscard]] std::expected<void, base::core::Error> Update(
      const contract::prim::Prototype& prototype,
      contract::prim::ChangeFlags flags) {
    const std::array<contract::prim::UpdatedPrototype, 1> updated = {
        contract::prim::UpdatedPrototype{.prototype = prototype,
                                         .changes = flags}};
    contract::prim::ChangeSet changes;
    changes.ids.prototypes =
        contract::prim::IdCount<contract::prim::PrototypeId>(1);
    changes.ids.materials =
        contract::prim::IdCount<contract::prim::MaterialId>(2);
    changes.prototypes.updated = updated;
    return check_.Check(changes);
  }

  // Prototype 0 at /quad, giving no member. An update fills in what it
  // gives.
  [[nodiscard]] static contract::prim::Prototype EmptyUpdate() {
    contract::prim::Prototype prototype;
    prototype.id = contract::prim::PrototypeId{0};
    prototype.path = "/quad";
    return prototype;
  }

  // The arrays that the quad's views point into. A test may break them.
  Quad quad_;
  // The check under test, holding material 0.
  ChangeSetCheck check_;
};

// A valid prototype passes. The quad, with every member set, passes the check.
TEST_F(PrimCheckTest, PassesTheQuad) { ExpectPassed(Add(QuadPrototype())); }

// A prototype needs points. The quad with no points fails.
TEST_F(PrimCheckTest, FailsAPrototypeWithoutPoints) {
  contract::prim::Prototype prototype = QuadPrototype();
  prototype.points = {};
  ExpectInconsistent(Add(prototype), "prototype 0 (/quad): no points");
}

// Motion samples have as many points as each other. Samples of 4 and of 3
// points fail.
TEST_F(PrimCheckTest, FailsMotionSamplesOfOtherCounts) {
  contract::prim::Prototype prototype = QuadPrototype();
  prototype.points = quad_.uneven_samples;
  ExpectInconsistent(Add(prototype),
                     "prototype 0 (/quad): motion samples of 4 and 3 points");
}

// A triangle indexes only the prototype's points. A triangle that names
// point 4 of 4 fails.
TEST_F(PrimCheckTest, FailsATriangleOfAPointNotHeld) {
  quad_.triangles.back() = {0, 2, 4};
  ExpectInconsistent(
      Add(QuadPrototype()),
      "prototype 0 (/quad): a triangle indexes a point not below 4");
}

// Every triangle has a source face. One source face for 2 triangles fails.
TEST_F(PrimCheckTest, FailsASourceFaceMissing) {
  contract::prim::Prototype prototype = QuadPrototype();
  prototype.source_faces = std::span(quad_.source_faces).first(1);
  ExpectInconsistent(Add(prototype),
                     "prototype 0 (/quad): 1 source faces, for 2 triangles");
}

// A source face names one of the polygons. Source face 1, of one polygon,
// fails.
TEST_F(PrimCheckTest, FailsASourceFacePastThePolygons) {
  quad_.source_faces.back() = 1;
  ExpectInconsistent(Add(QuadPrototype()),
                     "prototype 0 (/quad): a source face not below 1");
}

// Normals vary over the mesh. Constant normals fail.
TEST_F(PrimCheckTest, FailsConstantNormals) {
  contract::prim::Prototype prototype = QuadPrototype();
  prototype.normals.rate = contract::prim::PrimvarRate::kConstant;
  ExpectInconsistent(
      Add(prototype),
      "prototype 0 (/quad): its normals are not three floats at a "
      "rate but constant");
}

// Per-vertex normals have one value per point. 3 normals for 4 points fail.
TEST_F(PrimCheckTest, FailsNormalsFewerThanThePoints) {
  contract::prim::Prototype prototype = QuadPrototype();
  prototype.normals.floats = std::span(quad_.normals).first(9);
  ExpectInconsistent(
      Add(prototype),
      "prototype 0 (/quad): primvar normals has 3 values, 4 needed");
}

// A valid primvar of each rate passes. The quad passes with a constant
// primvar, and with a per-face, a per-vertex and a per-corner one.
TEST_F(PrimCheckTest, PassesAPrimvarOfEachRate) {
  ExpectPassed(AddWith(PrimvarOf("st", contract::prim::PrimvarRate::kConstant,
                                 2U, std::span(quad_.floats).first(4))));
  contract::prim::Prototype prototype = QuadPrototype();
  const std::array<contract::prim::Primvar, 3> primvars = {
      PrimvarOf("face", contract::prim::PrimvarRate::kPerFace, 1U, {},
                std::span(quad_.integers).first(1)),
      PrimvarOf("vertex", contract::prim::PrimvarRate::kPerVertex, 2U,
                quad_.floats),
      PrimvarOf("corner", contract::prim::PrimvarRate::kPerCorner, 1U,
                std::span(quad_.floats).first(4), {}, quad_.corners),
  };
  prototype.primvars = primvars;
  ChangeSetCheck fresh;
  const std::array<contract::prim::MaterialNetwork, 1> materials = {
      MaterialAt(contract::prim::MaterialId{0}, "/Looks/grey")};
  const std::array<contract::prim::Prototype, 1> added = {prototype};
  contract::prim::ChangeSet changes;
  changes.ids.prototypes =
      contract::prim::IdCount<contract::prim::PrototypeId>(1);
  changes.ids.materials =
      contract::prim::IdCount<contract::prim::MaterialId>(1);
  changes.materials.added = materials;
  changes.prototypes.added = added;
  ExpectPassed(fresh.Check(changes));
}

// A primvar has components. A primvar of 0 components fails.
TEST_F(PrimCheckTest, FailsAPrimvarWithoutComponents) {
  ExpectInconsistent(
      AddWith(PrimvarOf("st", contract::prim::PrimvarRate::kPerVertex, 0U)),
      "prototype 0 (/quad): primvar st has no components");
}

// A primvar holds floats or integers, not both. A primvar of both fails.
TEST_F(PrimCheckTest, FailsAPrimvarOfFloatsAndIntegers) {
  ExpectInconsistent(
      AddWith(PrimvarOf("st", contract::prim::PrimvarRate::kPerVertex, 1U,
                        std::span(quad_.floats).first(4), quad_.integers)),
      "prototype 0 (/quad): primvar st has both floats and integers");
}

// A primvar holds whole values. 8 numbers of 3 components fail.
TEST_F(PrimCheckTest, FailsAPrimvarOfPartOfAValue) {
  ExpectInconsistent(
      AddWith(PrimvarOf("st", contract::prim::PrimvarRate::kPerVertex, 3U,
                        quad_.floats)),
      "prototype 0 (/quad): primvar st has 8 numbers, not a multiple "
      "of its 3 components");
}

// A primvar's numbers are aligned to kBufferAlignment. Floats that start
// one float past an aligned address fail.
TEST_F(PrimCheckTest, FailsAPrimvarNotAligned) {
  ExpectInconsistent(
      AddWith(PrimvarOf("st", contract::prim::PrimvarRate::kPerVertex, 1U,
                        std::span(quad_.floats).subspan(1, 4))),
      "prototype 0 (/quad): its primvar st floats are not aligned to "
      "16 bytes");
}

// Only a per-corner primvar has indices. A per-vertex primvar with
// indices fails.
TEST_F(PrimCheckTest, FailsIndicesOfAPrimvarNotPerCorner) {
  ExpectInconsistent(
      AddWith(PrimvarOf("st", contract::prim::PrimvarRate::kPerVertex, 1U,
                        std::span(quad_.floats).first(4), {}, quad_.corners)),
      "prototype 0 (/quad): primvar st has indices, and is not per "
      "corner");
}

// A per-corner primvar has three indices per triangle. 3 indices for 2
// triangles fail.
TEST_F(PrimCheckTest, FailsCornerIndicesOfOtherTriangles) {
  ExpectInconsistent(
      AddWith(PrimvarOf("st", contract::prim::PrimvarRate::kPerCorner, 1U,
                        std::span(quad_.floats).first(4), {},
                        std::span(quad_.corners).first(3))),
      "prototype 0 (/quad): primvar st has 3 corner indices, for 2 "
      "triangles");
}

// A corner index names one of the primvar's values. Index 2, of 2 values,
// fails.
TEST_F(PrimCheckTest, FailsACornerIndexPastTheValues) {
  ExpectInconsistent(
      AddWith(PrimvarOf("st", contract::prim::PrimvarRate::kPerCorner, 1U,
                        std::span(quad_.floats).first(2), {}, quad_.corners)),
      "prototype 0 (/quad): primvar st indexes value 2, of 2");
}

// A constant primvar has at least one value. A constant primvar of none
// fails.
TEST_F(PrimCheckTest, FailsAConstantPrimvarWithoutAValue) {
  ExpectInconsistent(
      AddWith(PrimvarOf("st", contract::prim::PrimvarRate::kConstant, 1U)),
      "prototype 0 (/quad): primvar st has 0 values, 1 needed");
}

// A per-face primvar has one value per source face. 2 values for one face
// fail.
TEST_F(PrimCheckTest, FailsAPerFacePrimvarOfOtherFaces) {
  ExpectInconsistent(
      AddWith(PrimvarOf("st", contract::prim::PrimvarRate::kPerFace, 1U,
                        std::span(quad_.floats).first(2))),
      "prototype 0 (/quad): primvar st has 2 values, 1 needed");
}

// A prototype has a material. The quad with no material fails.
TEST_F(PrimCheckTest, FailsAPrototypeWithoutMaterial) {
  contract::prim::Prototype prototype = QuadPrototype();
  prototype.materials = {};
  ExpectInconsistent(Add(prototype), "prototype 0 (/quad): no material");
}

// A prototype reads only held materials. The quad that reads material 1,
// not held, fails.
TEST_F(PrimCheckTest, FailsAMaterialNotHeld) {
  quad_.materials.front() = contract::prim::MaterialId{1};
  ExpectInconsistent(Add(QuadPrototype()),
                     "prototype 0 (/quad): material 1 is not held");
}

// A prototype has no triangle materials, or one per triangle. 1 triangle
// material for 2 triangles fails.
TEST_F(PrimCheckTest, FailsTriangleMaterialsOfOtherTriangles) {
  contract::prim::Prototype prototype = QuadPrototype();
  prototype.triangle_materials = std::span(quad_.triangle_materials).first(1);
  ExpectInconsistent(
      Add(prototype),
      "prototype 0 (/quad): 1 triangle materials, for 2 triangles");
}

// A triangle material indexes the prototype's materials. Index 1, of one
// material, fails.
TEST_F(PrimCheckTest, FailsATriangleMaterialPastTheMaterials) {
  quad_.triangle_materials.back() = 1;
  ExpectInconsistent(Add(QuadPrototype()),
                     "prototype 0 (/quad): a triangle's material not below 1");
}

// A prototype has an instance. The quad with no instance fails.
TEST_F(PrimCheckTest, FailsAPrototypeWithoutInstance) {
  contract::prim::Prototype prototype = QuadPrototype();
  prototype.instances = {};
  ExpectInconsistent(Add(prototype), "prototype 0 (/quad): no instance");
}

// An instance has a transform. An instance with none fails.
TEST_F(PrimCheckTest, FailsAnInstanceWithoutTransform) {
  quad_.instances.front().to_world = {};
  ExpectInconsistent(Add(QuadPrototype()),
                     "prototype 0 (/quad), instance 0: no transform");
}

// An instance's primvars are constant. A per-vertex primvar on an instance
// fails.
TEST_F(PrimCheckTest, FailsAnInstancePrimvarNotConstant) {
  const std::array<contract::prim::Primvar, 1> primvars = {
      PrimvarOf("tint", contract::prim::PrimvarRate::kPerVertex, 1U,
                std::span(quad_.floats).first(1)),
  };
  quad_.instances.front().primvars = primvars;
  ExpectInconsistent(
      Add(QuadPrototype()),
      "prototype 0 (/quad), instance 0: primvar tint is not constant");
}

// A valid update of each flag passes, and the digest follows the values. The
// quad is updated in turn by placement, points, primvars with materials,
// emission, and topology. It then emits light, which it did not when it was
// added, so the digest is another.
TEST_F(PrimCheckTest, PassesAnUpdateOfEachMember) {
  ASSERT_TRUE(Add(QuadPrototype()).has_value());
  const std::uint64_t added = check_.HeldDigest();
  contract::prim::Prototype placed = EmptyUpdate();
  placed.instances = quad_.instances;
  ExpectPassed(Update(placed, contract::prim::ChangeFlags::kPlacement));
  contract::prim::Prototype moved = EmptyUpdate();
  moved.points = quad_.samples;
  ExpectPassed(Update(moved, contract::prim::ChangeFlags::kPoints));
  contract::prim::Prototype shaded = QuadPrototype();
  shaded.points = {};
  shaded.triangles = {};
  shaded.source_faces = {};
  shaded.face_vertex_counts = {};
  shaded.triangle_materials = {};
  shaded.instances = {};
  ExpectPassed(Update(shaded, contract::prim::ChangeFlags::kPrimvars |
                                  contract::prim::ChangeFlags::kMaterials));
  contract::prim::Prototype emitting = EmptyUpdate();
  contract::prim::Emission emission;
  emission.intensity = base::quantity::Nits<float>(10.0F);
  emitting.emission = emission;
  ExpectPassed(Update(emitting, contract::prim::ChangeFlags::kEmission));
  contract::prim::Prototype remeshed = QuadPrototype();
  remeshed.instances = {};
  ExpectPassed(Update(remeshed, contract::prim::ChangeFlags::kTopology |
                                    contract::prim::ChangeFlags::kPrimvars |
                                    contract::prim::ChangeFlags::kMaterials));
  EXPECT_NE(check_.HeldDigest(), added);
}

// An update keeps the prim's path. An update of prototype 0 at /other,
// held as /quad, fails.
TEST_F(PrimCheckTest, FailsAnUpdateOfAnotherPath) {
  ASSERT_TRUE(Add(QuadPrototype()).has_value());
  contract::prim::Prototype moved = EmptyUpdate();
  moved.path = "/other";
  moved.points = quad_.samples;
  ExpectInconsistent(Update(moved, contract::prim::ChangeFlags::kPoints),
                     "prototype 0 (/other): updated, and held as /quad");
}

// An update changes something. An update with kNone fails.
TEST_F(PrimCheckTest, FailsAnUpdateWithoutChange) {
  ASSERT_TRUE(Add(QuadPrototype()).has_value());
  ExpectInconsistent(Update(EmptyUpdate(), contract::prim::ChangeFlags::kNone),
                     "prototype 0 (/quad): updated with no change");
}

// New triangles come with new primvars and materials, which are counted by
// them. An update with kTopology alone fails.
TEST_F(PrimCheckTest, FailsATopologyWithoutItsPrimvarsAndMaterials) {
  ASSERT_TRUE(Add(QuadPrototype()).has_value());
  contract::prim::Prototype remeshed = QuadPrototype();
  remeshed.instances = {};
  ExpectInconsistent(Update(remeshed, contract::prim::ChangeFlags::kTopology),
                     "prototype 0 (/quad): its topology changed, without its "
                     "primvars and its materials, or with its points alone");
}

// An update gives only the members its flags name. A kPoints update that
// gives instances too fails.
TEST_F(PrimCheckTest, FailsAnUpdateGivingAMemberItsFlagsDoNotName) {
  ASSERT_TRUE(Add(QuadPrototype()).has_value());
  contract::prim::Prototype moved = EmptyUpdate();
  moved.points = quad_.samples;
  moved.instances = quad_.instances;
  ExpectInconsistent(
      Update(moved, contract::prim::ChangeFlags::kPoints),
      "prototype 0 (/quad): updated with its instances, which its "
      "flags do not name");
}

// New points without kTopology keep the number of points. 3 points for a
// quad of 4 fail.
TEST_F(PrimCheckTest, FailsPointsOfAnotherCountWithoutTopology) {
  ASSERT_TRUE(Add(QuadPrototype()).has_value());
  const std::array<std::span<const contract::prim::Float3>, 1> three = {
      quad_.three_points};
  contract::prim::Prototype moved = EmptyUpdate();
  moved.points = three;
  ExpectInconsistent(
      Update(moved, contract::prim::ChangeFlags::kPoints),
      "prototype 0 (/quad): its points changed from 4 to 3, and its "
      "topology did not");
}

// A kPlacement update gives an instance. A placement of no instance fails.
TEST_F(PrimCheckTest, FailsAPlacementWithoutInstance) {
  ASSERT_TRUE(Add(QuadPrototype()).has_value());
  ExpectInconsistent(
      Update(EmptyUpdate(), contract::prim::ChangeFlags::kPlacement),
      "prototype 0 (/quad): no instance");
}

// A prototype keeps its materials. Removing material 0, and not the quad that
// reads it, fails.
TEST_F(PrimCheckTest, FailsAMaterialRemovedThatAPrototypeKeptReads) {
  ASSERT_TRUE(Add(QuadPrototype()).has_value());
  const std::array removed = {contract::prim::MaterialId{0}};
  contract::prim::ChangeSet changes;
  changes.ids.prototypes =
      contract::prim::IdCount<contract::prim::PrototypeId>(1);
  changes.ids.materials =
      contract::prim::IdCount<contract::prim::MaterialId>(2);
  changes.materials.removed = removed;
  ExpectInconsistent(check_.Check(changes),
                     "prototype 0 (/quad): reads material 0, not held");
}

// A material's surface is one of its nodes. Surface node 1, of one node,
// fails.
TEST_F(PrimCheckTest, FailsAMaterialWhoseSurfaceIsNoNode) {
  contract::prim::MaterialNetwork material =
      MaterialAt(contract::prim::MaterialId{1}, "/Looks/bad");
  material.surface.node = contract::prim::NodeIndex(1);
  const std::array<contract::prim::MaterialNetwork, 1> materials = {material};
  contract::prim::ChangeSet changes;
  changes.ids.materials =
      contract::prim::IdCount<contract::prim::MaterialId>(2);
  changes.materials.added = materials;
  ExpectInconsistent(check_.Check(changes),
                     "material 1 (/Looks/bad): its surface is node 1, of 1");
}

// A node's inputs come from the material's nodes. An input from node 2, of
// one node, fails.
TEST_F(PrimCheckTest, FailsAnInputFromANodeNotOfTheMaterial) {
  const std::array<contract::prim::Connection, 1> connections = {
      contract::prim::Connection{.input = "base_color",
                                 .node = contract::prim::NodeIndex(2),
                                 .output = "out"}};
  const std::array<contract::prim::MaterialNode, 1> nodes = {
      contract::prim::MaterialNode{
          .name = "surface",
          .kind = contract::prim::ShaderKind::kMaterialX,
          .shader = "ND_standard_surface_surfaceshader",
          .parameters = {},
          .connections = connections},
  };
  const std::array<contract::prim::MaterialNetwork, 1> materials = {
      MaterialAt(contract::prim::MaterialId{1}, "/Looks/bad", nodes)};
  contract::prim::ChangeSet changes;
  changes.ids.materials =
      contract::prim::IdCount<contract::prim::MaterialId>(2);
  changes.materials.added = materials;
  ExpectInconsistent(
      check_.Check(changes),
      "material 1 (/Looks/bad), node surface: input base_color comes "
      "from node 2, of 1");
}

// A node's array parameter is aligned to kBufferAlignment. Weights that
// start one float past an aligned address fail.
TEST_F(PrimCheckTest, FailsAnArrayParameterNotAligned) {
  const std::array<contract::prim::Parameter, 1> parameters = {
      contract::prim::Parameter{
          .name = "weights",
          .value = std::span<const float>(quad_.floats).subspan(1, 2)}};
  const std::array<contract::prim::MaterialNode, 1> nodes = {
      contract::prim::MaterialNode{
          .name = "surface",
          .kind = contract::prim::ShaderKind::kMaterialX,
          .shader = "ND_standard_surface_surfaceshader",
          .parameters = parameters,
          .connections = {}},
  };
  const std::array<contract::prim::MaterialNetwork, 1> materials = {
      MaterialAt(contract::prim::MaterialId{1}, "/Looks/bad", nodes)};
  contract::prim::ChangeSet changes;
  changes.ids.materials =
      contract::prim::IdCount<contract::prim::MaterialId>(2);
  changes.materials.added = materials;
  ExpectInconsistent(
      check_.Check(changes),
      "material 1 (/Looks/bad), node surface: its parameter weights "
      "are not aligned to 16 bytes");
}

// A material may read a texture that the same change set adds. Material 1 and
// texture 0, which it reads, are added together and pass.
TEST_F(PrimCheckTest, PassesAMaterialReadingATextureAddedWithIt) {
  const std::array<contract::prim::Texture, 1> textures = {
      contract::prim::Texture{.id = contract::prim::TextureId{0},
                              .file = "/textures/wood.exr",
                              .color_space = "ACEScg"}};
  const std::array<contract::prim::Parameter, 2> parameters = {
      contract::prim::Parameter{.name = "file",
                                .value = contract::prim::TextureId{0}},
      contract::prim::Parameter{.name = "weights",
                                .value = std::span<const float>(quad_.floats)},
  };
  const std::array<contract::prim::MaterialNode, 1> nodes = {
      contract::prim::MaterialNode{
          .name = "image",
          .kind = contract::prim::ShaderKind::kMaterialX,
          .shader = "ND_image_color3",
          .parameters = parameters,
          .connections = {}},
  };
  const std::array<contract::prim::MaterialNetwork, 1> materials = {
      MaterialAt(contract::prim::MaterialId{1}, "/Looks/wood", nodes)};
  contract::prim::ChangeSet changes;
  changes.ids.materials =
      contract::prim::IdCount<contract::prim::MaterialId>(2);
  changes.ids.textures = contract::prim::IdCount<contract::prim::TextureId>(1);
  changes.materials.added = materials;
  changes.textures.added = textures;
  ExpectPassed(check_.Check(changes));
}

// A texture's file is absolute. The file wood.exr fails.
TEST_F(PrimCheckTest, FailsATextureOfARelativeFile) {
  const std::array<contract::prim::Texture, 1> textures = {
      contract::prim::Texture{.id = contract::prim::TextureId{0},
                              .file = "wood.exr",
                              .color_space = "ACEScg"}};
  contract::prim::ChangeSet changes;
  changes.ids.materials =
      contract::prim::IdCount<contract::prim::MaterialId>(2);
  changes.ids.textures = contract::prim::IdCount<contract::prim::TextureId>(1);
  changes.textures.added = textures;
  ExpectInconsistent(check_.Check(changes),
                     "texture 0 (wood.exr): its file is not absolute");
}

// A texture has a color space. A texture with an empty one fails.
TEST_F(PrimCheckTest, FailsATextureWithoutColorSpace) {
  const std::array<contract::prim::Texture, 1> textures = {
      contract::prim::Texture{.id = contract::prim::TextureId{0},
                              .file = "/wood.exr",
                              .color_space = ""}};
  contract::prim::ChangeSet changes;
  changes.ids.materials =
      contract::prim::IdCount<contract::prim::MaterialId>(2);
  changes.ids.textures = contract::prim::IdCount<contract::prim::TextureId>(1);
  changes.textures.added = textures;
  ExpectInconsistent(check_.Check(changes),
                     "texture 0 (/wood.exr): no color space");
}

// A camera has a transform. A camera with none fails.
TEST_F(PrimCheckTest, FailsACameraWithoutTransform) {
  contract::prim::Camera camera;
  camera.id = contract::prim::CameraId{0};
  camera.path = "/cam";
  const std::array<contract::prim::Camera, 1> cameras = {camera};
  contract::prim::ChangeSet changes;
  changes.ids.materials =
      contract::prim::IdCount<contract::prim::MaterialId>(2);
  changes.ids.cameras = contract::prim::IdCount<contract::prim::CameraId>(1);
  changes.cameras.added = cameras;
  ExpectInconsistent(check_.Check(changes), "camera 0 (/cam): no transform");
}

// A dome light, of no texture, guided by `portals`.
contract::prim::Light::Dome DomeGuidedBy(
    std::span<const contract::prim::LightId> portals) {
  return {
      .texture = std::nullopt,
      .format = contract::prim::DomeTextureFormat::kAutomatic,
      .orientation =
          base::math::Transformd<base::math::Dome, base::math::Light>(),
      .portals = portals,
  };
}

// Tests of the lights a change set adds. Each light has one instance, at the
// identity, and its tilt factor.
class LightCheckTest : public ::testing::Test {
 protected:
  // The light `id` at `path`, of `shape`, with one instance.
  [[nodiscard]] contract::prim::Light LightAt(
      contract::prim::LightId id, std::string_view path,
      contract::prim::Light::Shape shape) const {
    contract::prim::Light light;
    light.id = id;
    light.path = path;
    light.shape = std::move(shape);
    light.instances = instances_;
    light.tilt_factors = tilt_factors_;
    return light;
  }

  // Checks a change set that adds `lights`, of `count` light ids.
  [[nodiscard]] std::expected<void, base::core::Error> Add(
      std::span<const contract::prim::Light> lights, std::uint32_t count = 1) {
    contract::prim::ChangeSet changes;
    changes.ids.lights =
        contract::prim::IdCount<contract::prim::LightId>(count);
    changes.lights.added = lights;
    return check_.Check(changes);
  }

  // The one instance's transform, the identity.
  alignas(contract::prim::kBufferAlignment)
      std::array<base::math::Transformd<base::math::Light, base::math::World>,
                 1> transforms_{};
  // Ones, for tilt factors and primvar values.
  alignas(contract::prim::kBufferAlignment) std::array<float, 4> numbers_ = {
      1.0F, 1.0F, 1.0F, 1.0F};
  // The candelas of an IES profile, of 1 cd each.
  alignas(contract::prim::kBufferAlignment)
      std::array<base::quantity::Candelas<float>, 2> candelas_ = {
          base::quantity::Candelas<float>(1.0F),
          base::quantity::Candelas<float>(1.0F)};
  // The angles of an IES profile.
  alignas(contract::prim::kBufferAlignment)
      std::array<base::quantity::Radians<float>, 2> angles_ = {
          base::quantity::Radians<float>(1.0F),
          base::quantity::Radians<float>(1.0F)};
  // One tilt factor, for the one instance. It applies no tilt.
  std::span<const float> tilt_factors_ = std::span(numbers_).first(1);
  // Where each light is placed: once, at the identity.
  std::array<contract::prim::LightInstance, 1> instances_ = {
      contract::prim::LightInstance{.to_world = transforms_, .primvars = {}}};
  // The check under test, which starts holding nothing.
  ChangeSetCheck check_;
};

// A valid light of each shape passes. A sphere, a disk, a cylinder, a
// distant light and a rect pass together.
TEST_F(LightCheckTest, PassesALightOfEachShape) {
  const std::array<contract::prim::Light, 5> lights = {
      LightAt(contract::prim::LightId{0}, "/sphere",
              contract::prim::Light::Sphere{.radius = Meters(0.5)}),
      LightAt(contract::prim::LightId{1}, "/disk",
              contract::prim::Light::Disk{.radius = Meters(0.5)}),
      LightAt(contract::prim::LightId{2}, "/cylinder",
              contract::prim::Light::Cylinder{.length = Meters(1.0),
                                              .radius = Meters(0.1)}),
      LightAt(contract::prim::LightId{3}, "/sun",
              contract::prim::Light::Distant{.angular_diameter = kSunDiameter}),
      LightAt(contract::prim::LightId{4}, "/rect",
              contract::prim::Light::Rect{.width = Meters(1.0),
                                          .height = Meters(1.0),
                                          .texture = std::nullopt}),
  };
  ExpectPassed(Add(lights, 5));
}

// A light reads only held textures. A rect light that reads texture 0, not
// held, fails.
TEST_F(LightCheckTest, FailsARectWhoseTextureIsNotHeld) {
  const std::array<contract::prim::Light, 1> lights = {
      LightAt(
          contract::prim::LightId{0}, "/rect",
          contract::prim::Light::Rect{.width = Meters(1.0),
                                      .height = Meters(1.0),
                                      .texture = contract::prim::TextureId{0}}),
  };
  contract::prim::ChangeSet changes;
  changes.ids.lights = contract::prim::IdCount<contract::prim::LightId>(1);
  changes.ids.textures = contract::prim::IdCount<contract::prim::TextureId>(1);
  changes.lights.added = lights;
  ExpectInconsistent(check_.Check(changes),
                     "light 0 (/rect): texture 0 is not held");
}

// A light's instances have no primvars. An instance with a constant
// primvar fails.
TEST_F(LightCheckTest, FailsAnInstanceWithPrimvars) {
  const std::array<contract::prim::Primvar, 1> primvars = {
      PrimvarOf("tint", contract::prim::PrimvarRate::kConstant, 1U, numbers_)};
  instances_.front().primvars = primvars;
  const std::array<contract::prim::Light, 1> lights = {
      LightAt(contract::prim::LightId{0}, "/sphere",
              contract::prim::Light::Sphere{.radius = Meters(0.5)})};
  ExpectInconsistent(Add(lights),
                     "light 0 (/sphere): an instance has primvars");
}

// An IES profile has one candela per pair of angles. 1 candela for 2
// angles fails.
TEST_F(LightCheckTest, FailsAnIesProfileOfTooFewCandelas) {
  contract::prim::Light light =
      LightAt(contract::prim::LightId{0}, "/spot",
              contract::prim::Light::Sphere{.radius = Meters(0.1)});
  light.ies_profile = contract::prim::IesProfile{
      .vertical_angles = std::span(angles_).first(2),
      .horizontal_angles = std::span(angles_).first(1),
      .candelas = std::span(candelas_).first(1),
  };
  const std::array<contract::prim::Light, 1> lights = {light};
  ExpectInconsistent(
      Add(lights),
      "light 0 (/spot): its IES profile has 1 candelas for 2 angles");
}

// An IES profile that fills its angles passes. 2 candelas for 2 angles
// pass.
TEST_F(LightCheckTest, PassesAnIesProfileThatFillsItsAngles) {
  contract::prim::Light light =
      LightAt(contract::prim::LightId{0}, "/spot",
              contract::prim::Light::Sphere{.radius = Meters(0.1)});
  light.ies_profile = contract::prim::IesProfile{
      .vertical_angles = std::span(angles_).first(2),
      .horizontal_angles = std::span(angles_).first(1),
      .candelas = std::span(candelas_).first(2),
  };
  const std::array<contract::prim::Light, 1> lights = {light};
  ExpectPassed(Add(lights));
}

// A light has one tilt factor per instance. 0 tilt factors for 1 instance
// fail.
TEST_F(LightCheckTest, FailsATiltFactorMissing) {
  contract::prim::Light light =
      LightAt(contract::prim::LightId{0}, "/sphere",
              contract::prim::Light::Sphere{.radius = Meters(0.5)});
  light.tilt_factors = {};
  const std::array<contract::prim::Light, 1> lights = {light};
  ExpectInconsistent(Add(lights),
                     "light 0 (/sphere): 0 tilt factors for 1 instances");
}

// A light has an instance. A light with none fails.
TEST_F(LightCheckTest, FailsALightWithoutInstance) {
  contract::prim::Light light =
      LightAt(contract::prim::LightId{0}, "/sphere",
              contract::prim::Light::Sphere{.radius = Meters(0.5)});
  light.instances = {};
  light.tilt_factors = {};
  const std::array<contract::prim::Light, 1> lights = {light};
  ExpectInconsistent(Add(lights), "light 0 (/sphere): no instance");
}

// A dome light may name a held portal. A dome and its portal, added together,
// pass, though the dome comes first.
TEST_F(LightCheckTest, PassesADomeGuidedByAPortal) {
  const std::array portals = {contract::prim::LightId{1}};
  const std::array<contract::prim::Light, 2> lights = {
      LightAt(contract::prim::LightId{0}, "/dome", DomeGuidedBy(portals)),
      LightAt(contract::prim::LightId{1}, "/window",
              contract::prim::Light::Portal{.width = Meters(1.0),
                                            .height = Meters(2.0)}),
  };
  ExpectPassed(Add(lights, 2));
}

// A light that a dome light names as a portal has the shape of a portal. A dome
// that names a sphere light fails.
TEST_F(LightCheckTest, FailsADomeGuidedByALightNotAPortal) {
  const std::array portals = {contract::prim::LightId{1}};
  const std::array<contract::prim::Light, 2> lights = {
      LightAt(contract::prim::LightId{0}, "/dome", DomeGuidedBy(portals)),
      LightAt(contract::prim::LightId{1}, "/sphere",
              contract::prim::Light::Sphere{.radius = Meters(0.5)}),
  };
  ExpectInconsistent(Add(lights, 2),
                     "light 0 (/dome): its portal 1 is not a portal held");
}

// A dome light keeps its portals. Removing the portal, and not the dome that
// names it, fails.
TEST_F(LightCheckTest, FailsAPortalRemovedThatADomeKeptReads) {
  const std::array portals = {contract::prim::LightId{1}};
  const std::array<contract::prim::Light, 2> lights = {
      LightAt(contract::prim::LightId{0}, "/dome", DomeGuidedBy(portals)),
      LightAt(contract::prim::LightId{1}, "/window",
              contract::prim::Light::Portal{.width = Meters(1.0),
                                            .height = Meters(2.0)}),
  };
  ASSERT_TRUE(Add(lights, 2).has_value());
  contract::prim::ChangeSet changes;
  changes.ids.lights = contract::prim::IdCount<contract::prim::LightId>(2);
  changes.lights.removed = std::span(portals);
  ExpectInconsistent(check_.Check(changes),
                     "light 0 (/dome): its portal 1 is not a portal held");
}

// The parameter of a texture reader that names `texture`.
std::array<contract::prim::Parameter, 1> FileParameter(
    contract::prim::TextureId texture) {
  return {contract::prim::Parameter{.name = "file", .value = texture}};
}

// An image node, which reads the texture that `parameters` name.
std::array<contract::prim::MaterialNode, 1> ImageNode(
    std::span<const contract::prim::Parameter> parameters) {
  return {contract::prim::MaterialNode{
      .name = "image",
      .kind = contract::prim::ShaderKind::kMaterialX,
      .shader = "ND_image_color3",
      .parameters = parameters,
      .connections = {}}};
}

// Tests of the textures a change set removes. The check starts with textures 0
// and 1 held. Three prims read texture 0: material 0, the rect light 0 and the
// dome light 1. A test of one reader removes the others together with the
// texture.
class TextureRemovalTest : public LightCheckTest {
 protected:
  void SetUp() override {
    const std::array<contract::prim::Texture, 2> textures = {
        contract::prim::Texture{.id = contract::prim::TextureId{0},
                                .file = "/textures/wood.exr",
                                .color_space = "ACEScg"},
        contract::prim::Texture{.id = contract::prim::TextureId{1},
                                .file = "/textures/stone.exr",
                                .color_space = "ACEScg"}};
    const std::array<contract::prim::Light, 2> lights = {
        RectReading(contract::prim::TextureId{0}),
        DomeReading(contract::prim::TextureId{0})};
    contract::prim::ChangeSet changes = NoChange();
    changes.textures.added = textures;
    changes.materials.added = wood_;
    changes.lights.added = lights;
    ExpectPassed(check_.Check(changes));
  }

  // A change set that changes nothing, with the number of ids of each kind.
  [[nodiscard]] static contract::prim::ChangeSet NoChange() {
    contract::prim::ChangeSet changes;
    changes.ids.textures =
        contract::prim::IdCount<contract::prim::TextureId>(2);
    changes.ids.materials =
        contract::prim::IdCount<contract::prim::MaterialId>(1);
    changes.ids.lights = contract::prim::IdCount<contract::prim::LightId>(2);
    return changes;
  }

  // A change set that removes texture 0, and `materials` and `lights`.
  [[nodiscard]] static contract::prim::ChangeSet RemovingTextureAnd(
      std::span<const contract::prim::MaterialId> materials,
      std::span<const contract::prim::LightId> lights) {
    contract::prim::ChangeSet changes = NoChange();
    changes.textures.removed = kTexture;
    changes.materials.removed = materials;
    changes.lights.removed = lights;
    return changes;
  }

  // The rect light 0, which reads `texture`.
  [[nodiscard]] contract::prim::Light RectReading(
      contract::prim::TextureId texture) const {
    return LightAt(
        contract::prim::LightId{0}, "/rect",
        contract::prim::Light::Rect{
            .width = Meters(1.0), .height = Meters(1.0), .texture = texture});
  }

  // The dome light 1, which reads `texture`.
  [[nodiscard]] contract::prim::Light DomeReading(
      contract::prim::TextureId texture) const {
    contract::prim::Light::Dome dome = DomeGuidedBy({});
    dome.texture = texture;
    return LightAt(contract::prim::LightId{1}, "/dome", dome);
  }

  // The texture that the tests remove.
  static constexpr std::array kTexture = {contract::prim::TextureId{0}};
  // The material that reads it.
  static constexpr std::array kWood = {contract::prim::MaterialId{0}};
  // The lights that read it: the rect, and then the dome.
  static constexpr std::array kLights = {contract::prim::LightId{0},
                                         contract::prim::LightId{1}};

  // Material 0, whose one node reads texture 0.
  std::array<contract::prim::Parameter, 1> wood_file_ =
      FileParameter(contract::prim::TextureId{0});
  std::array<contract::prim::MaterialNode, 1> wood_nodes_ =
      ImageNode(wood_file_);
  std::array<contract::prim::MaterialNetwork, 1> wood_ = {
      MaterialAt(contract::prim::MaterialId{0}, "/Looks/wood", wood_nodes_)};
};

// A material keeps its textures. Removing texture 0, and not the material that
// reads it, fails.
TEST_F(TextureRemovalTest, FailsATextureRemovedThatAMaterialKeptReads) {
  ExpectInconsistent(check_.Check(RemovingTextureAnd({}, kLights)),
                     "material 0 (/Looks/wood): reads texture 0, not held");
}

// A light keeps its texture. Removing texture 0, and not the rect or the dome
// that reads it, fails.
TEST_F(TextureRemovalTest, FailsATextureRemovedThatALightKeptReads) {
  const std::span<const contract::prim::LightId> lights = kLights;
  ExpectInconsistent(check_.Check(RemovingTextureAnd(kWood, lights.last(1))),
                     "light 0 (/rect): reads texture 0, not held");
  ExpectInconsistent(check_.Check(RemovingTextureAnd(kWood, lights.first(1))),
                     "light 1 (/dome): reads texture 0, not held");
}

// A texture may go together with everything that reads it.
TEST_F(TextureRemovalTest, PassesATextureRemovedWithItsReaders) {
  ExpectPassed(check_.Check(RemovingTextureAnd(kWood, kLights)));
}

// A texture may go once its readers read another. The change set that removes
// texture 0 updates the material and the two lights to read texture 1.
TEST_F(TextureRemovalTest, PassesATextureRemovedWhoseReadersReadAnother) {
  const auto file = FileParameter(contract::prim::TextureId{1});
  const auto nodes = ImageNode(file);
  const std::array<contract::prim::MaterialNetwork, 1> materials = {
      MaterialAt(contract::prim::MaterialId{0}, "/Looks/wood", nodes)};
  const std::array<contract::prim::Light, 2> lights = {
      RectReading(contract::prim::TextureId{1}),
      DomeReading(contract::prim::TextureId{1})};
  contract::prim::ChangeSet changes = RemovingTextureAnd({}, {});
  changes.materials.updated = materials;
  changes.lights.updated = lights;
  ExpectPassed(check_.Check(changes));
}

// A change set updates a light at most once. Light 0 updated twice fails.
TEST_F(LightCheckTest, FailsALightUpdatedTwice) {
  const std::array<contract::prim::Light, 1> light = {
      LightAt(contract::prim::LightId{0}, "/sphere",
              contract::prim::Light::Sphere{.radius = Meters(0.5)})};
  ASSERT_TRUE(Add(light).has_value());
  const std::array<contract::prim::Light, 2> twice = {light.front(),
                                                      light.front()};
  contract::prim::ChangeSet changes;
  changes.ids.lights = contract::prim::IdCount<contract::prim::LightId>(1);
  changes.lights.updated = twice;
  ExpectInconsistent(check_.Check(changes), "light 0: updated twice");
}

// Every held id stays below its kind's count. A light count of 0, with
// light 0 held, fails.
TEST_F(LightCheckTest, FailsALightStillHeldPastItsCount) {
  const std::array<contract::prim::Light, 1> light = {
      LightAt(contract::prim::LightId{0}, "/sphere",
              contract::prim::Light::Sphere{.radius = Meters(0.5)})};
  ASSERT_TRUE(Add(light).has_value());
  contract::prim::ChangeSet changes;
  changes.ids.lights = contract::prim::IdCount<contract::prim::LightId>(0);
  ExpectInconsistent(
      check_.Check(changes),
      "light 0: still held, and its id is not below their count, 0");
}

// The log says what each change set holds, and changes no result. With the
// debug and trace messages on, change sets that add, update and remove prims
// still pass. The log says that they are consistent, and names the material,
// the light, the camera and the texture by path or file.
TEST_F(PrimCheckTest, LogsWhatItChecksAtTrace) {
  std::optional<base::diagnostic::testing::LogCapture> logging(
      std::in_place,
      base::diagnostic::LogFilter(base::diagnostic::LogLevel::kTrace));
  const auto quad = Add(QuadPrototype());
  const std::array<contract::prim::Texture, 1> textures = {
      contract::prim::Texture{.id = contract::prim::TextureId{0},
                              .file = "/a.exr",
                              .color_space = "ACEScg"}};
  const std::array<contract::prim::Camera, 1> cameras = {
      contract::prim::Camera{.id = contract::prim::CameraId{0},
                             .path = "/cam",
                             .camera_to_world = kTransforms.matrices,
                             .focal_length = Meters(0.05)}};
  alignas(contract::prim::kBufferAlignment) const std::array<
      base::math::Transformd<base::math::Light, base::math::World>, 1>
      sun_at{};
  const std::array<contract::prim::LightInstance, 1> sun_instances = {
      contract::prim::LightInstance{.to_world = sun_at, .primvars = {}}};
  contract::prim::Light sun;
  sun.id = contract::prim::LightId{0};
  sun.path = "/sun";
  sun.shape = contract::prim::Light::Distant{.angular_diameter = kSunDiameter};
  sun.instances = sun_instances;
  sun.tilt_factors = std::span(quad_.floats).first(1);
  const std::array<contract::prim::Light, 1> lights = {sun};
  const std::array<contract::prim::MaterialNetwork, 1> materials = {
      MaterialAt(contract::prim::MaterialId{1}, "/Looks/red")};
  contract::prim::Prototype placed = EmptyUpdate();
  placed.instances = quad_.instances;
  const std::array<contract::prim::UpdatedPrototype, 1> updated = {
      contract::prim::UpdatedPrototype{
          .prototype = placed,
          .changes = contract::prim::ChangeFlags::kPlacement}};
  contract::prim::ChangeSet changes;
  changes.ids = {
      .prototypes = contract::prim::IdCount<contract::prim::PrototypeId>(1),
      .lights = contract::prim::IdCount<contract::prim::LightId>(1),
      .materials = contract::prim::IdCount<contract::prim::MaterialId>(2),
      .cameras = contract::prim::IdCount<contract::prim::CameraId>(1),
      .textures = contract::prim::IdCount<contract::prim::TextureId>(1)};
  changes.prototypes.updated = updated;
  changes.lights.added = lights;
  changes.materials.added = materials;
  changes.cameras.added = cameras;
  changes.textures.added = textures;
  const auto checked = check_.Check(changes);
  contract::prim::ChangeSet removal;
  removal.ids = changes.ids;
  const std::array removed_materials = {contract::prim::MaterialId{1}};
  const std::array removed_lights = {contract::prim::LightId{0}};
  const std::array removed_cameras = {contract::prim::CameraId{0}};
  const std::array removed_textures = {contract::prim::TextureId{0}};
  removal.materials.removed = removed_materials;
  removal.lights.removed = removed_lights;
  removal.cameras.removed = removed_cameras;
  removal.textures.removed = removed_textures;
  const auto removed = check_.Check(removal);
  const std::string lines = logging->Text();
  logging.reset();
  ExpectPassed(quad);
  ExpectPassed(checked);
  ExpectPassed(removed);
  for (const std::string_view expected :
       {"change set check: change set", "is consistent", "/Looks/red", "/sun",
        "/cam", "/a.exr"}) {
    EXPECT_TRUE(lines.contains(expected)) << expected << " in:\n" << lines;
  }
}

}  // namespace
}  // namespace umbra::device::validation
