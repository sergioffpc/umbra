// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a CPU device counts its copies of the prims that it receives
// (src/device/cpu/copies.h). The counts go into the figures of its commit,
// which a run reports (include/umbra/contract/metric/commit_figures.h).
//
// The copies of small arrays share larger pieces of memory, called chunks. An
// array larger than a chunk gets one of its own. So the tests use a mesh whose
// largest arrays are larger than any shared chunk, and check three things:
//
// - a commit counts every array that it copies, whatever its size, in
//   copied_bytes and in held_bytes;
// - an update copies only the groups of arrays that its flags name;
// - the copies of a prototype that is removed leave held_bytes.

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/base/bridge/embree/embree.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/device/cpu/cpu_device.h"

namespace umbra::device::cpu {
namespace {

// The triangles of the mesh. Its points, three per triangle, take 384 KiB.
// That is six times the largest chunk an arena opens for small arrays. Its
// triangles take 96 KiB.
constexpr std::uint32_t kTriangles = 8192;

// A mesh of kTriangles small triangles side by side along x. Each triangle
// has points of its own. The mesh is placed once. The change set's views
// point into its arrays, so it is neither copied nor moved.
class Mesh {
 public:
  Mesh() : face_vertex_counts_(kTriangles, 3) {
    points_.reserve(std::size_t{kTriangles} * 3);
    for (std::uint32_t triangle = 0; triangle < kTriangles; ++triangle) {
      const auto x = static_cast<float>(triangle) * 0.01F;
      const auto first = static_cast<std::uint32_t>(points_.size());
      points_.push_back({.value = {x, 0.0F, 0.0F}, .padding = 0.0F});
      points_.push_back({.value = {x + 0.01F, 0.0F, 0.0F}, .padding = 0.0F});
      points_.push_back({.value = {x, 0.01F, 0.0F}, .padding = 0.0F});
      triangles_.push_back({first, first + 1, first + 2});
      source_faces_.push_back(triangle);
    }
    samples_.at(0) = points_;
    prototype_.id = contract::prim::PrototypeId{0};
    prototype_.path = "/Mesh";
    prototype_.points = samples_;
    prototype_.triangles = triangles_;
    prototype_.source_faces = source_faces_;
    prototype_.face_vertex_counts = face_vertex_counts_;
    prototype_.instances = instances_;
  }
  Mesh(const Mesh&) = delete;
  Mesh& operator=(const Mesh&) = delete;
  Mesh(Mesh&&) = delete;
  Mesh& operator=(Mesh&&) = delete;
  ~Mesh() = default;

  // The mesh as a prototype. It is valid while the mesh lives.
  [[nodiscard]] const contract::prim::Prototype& prototype() const {
    return prototype_;
  }

  // The bytes of the mesh's points, and of its topology: its triangles,
  // source faces and face vertex counts.
  [[nodiscard]] base::quantity::Bytes point_bytes() const {
    return base::quantity::BytesOf<contract::prim::Float3>(points_.size());
  }
  [[nodiscard]] base::quantity::Bytes topology_bytes() const {
    return base::quantity::BytesOf<contract::prim::Triangle>(
               triangles_.size()) +
           base::quantity::BytesOf<std::uint32_t>(source_faces_.size() +
                                                  face_vertex_counts_.size());
  }

 private:
  // Three points per triangle, shared with no other triangle.
  std::vector<contract::prim::Float3> points_;
  // The one motion sample of the points, a view of points_.
  std::array<std::span<const contract::prim::Float3>, 1> samples_;
  // Indices into points_.
  std::vector<contract::prim::Triangle> triangles_;
  // Each triangle is its own source face: i for triangle i.
  std::vector<std::uint32_t> source_faces_;
  // 3 for every source face.
  std::vector<std::uint32_t> face_vertex_counts_;
  // The one instance's object-to-world transform, the identity.
  std::array<base::math::Transformd<base::math::Object, base::math::World>, 1>
      placement_{};
  // The one instance, a view of placement_.
  std::array<contract::prim::Instance, 1> instances_{
      contract::prim::Instance{.to_world = placement_, .primvars = {}}};
  // Views of the members above.
  contract::prim::Prototype prototype_;
};

// Returns the change set that adds `prototype` to a device that holds
// nothing.
contract::prim::ChangeSet Added(const contract::prim::Prototype& prototype) {
  contract::prim::ChangeSet changes;
  changes.ids.prototypes =
      contract::prim::IdCount<contract::prim::PrototypeId>(1);
  changes.prototypes.added = std::span(&prototype, 1);
  return changes;
}

// The counts cover every array, whatever its size. A commit copies every
// array of the prototype, the large ones too, and the device holds them
// after it.
TEST(CpuCopiesTest, CountsEveryArrayCopiedAndHeld) {
  ASSERT_TRUE(base::bridge::embree::Initialize().has_value());
  const Mesh mesh;
  CpuDevice device(base::identity::NumaNode{0});
  ASSERT_TRUE(device.Commit(Added(mesh.prototype())).has_value());

  const contract::metric::CommitFigures figures = device.last_commit();
  const base::quantity::Bytes arrays =
      mesh.point_bytes() + mesh.topology_bytes();
  EXPECT_GE(figures.copied_bytes, arrays);
  EXPECT_GE(figures.held_bytes, figures.copied_bytes);
}

// An update copies only the groups its flags name. An update of the
// points copies the points alone, not the topology the device keeps.
TEST(CpuCopiesTest, CopiesOnlyThePointsOfAPointsUpdate) {
  ASSERT_TRUE(base::bridge::embree::Initialize().has_value());
  const Mesh mesh;
  CpuDevice device(base::identity::NumaNode{0});
  ASSERT_TRUE(device.Commit(Added(mesh.prototype())).has_value());

  std::array<contract::prim::UpdatedPrototype, 1> updates;
  updates.at(0).prototype.id = contract::prim::PrototypeId{0};
  updates.at(0).prototype.path = mesh.prototype().path;
  updates.at(0).prototype.points = mesh.prototype().points;
  updates.at(0).changes = contract::prim::ChangeFlags::kPoints;
  contract::prim::ChangeSet update;
  update.ids.prototypes =
      contract::prim::IdCount<contract::prim::PrototypeId>(1);
  update.prototypes.updated = updates;
  ASSERT_TRUE(device.Commit(update).has_value());

  const base::quantity::Bytes copied = device.last_commit().copied_bytes;
  EXPECT_GE(copied, mesh.point_bytes());
  EXPECT_LT(copied, mesh.point_bytes() + mesh.topology_bytes());
}

// A removed prototype's copies leave held_bytes. Removing the prototype
// frees its copies, so the device holds at least their bytes less.
TEST(CpuCopiesTest, ReleasesTheCopiesOfARemovedPrototype) {
  ASSERT_TRUE(base::bridge::embree::Initialize().has_value());
  const Mesh mesh;
  CpuDevice device(base::identity::NumaNode{0});
  ASSERT_TRUE(device.Commit(Added(mesh.prototype())).has_value());
  const base::quantity::Bytes held = device.last_commit().held_bytes;

  const std::array<contract::prim::PrototypeId, 1> removed = {
      contract::prim::PrototypeId{0}};
  contract::prim::ChangeSet removal;
  removal.ids.prototypes =
      contract::prim::IdCount<contract::prim::PrototypeId>(1);
  removal.prototypes.removed = removed;
  ASSERT_TRUE(device.Commit(removal).has_value());

  EXPECT_LE(device.last_commit().held_bytes,
            held - mesh.point_bytes() - mesh.topology_bytes());
}

}  // namespace
}  // namespace umbra::device::cpu
