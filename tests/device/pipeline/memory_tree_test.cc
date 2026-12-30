// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the memory tree (include/umbra/device/pipeline/memory_tree.h). They
// check that:
//
// - each node sums its own bytes and its children's, minimum and maximum
//   alike, and the root and the bytes of no prim sum to the device's total;
// - a texture that two prims use counts once, at their nearest common
//   ancestor, as shared by 2 prims;
// - an item shared across the root names up to three of its users;
// - a prototype of 10000 instances counts its geometry once, at the ancestor
//   of its instances;
// - a view folds the small children of a node into "the rest of <path>", and
//   its sums stay whole;
// - a place that is not an absolute path, or names no prim of the estimate,
//   is refused.

#include "umbra/device/pipeline/memory_tree.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "estimated_scene.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/frame_counts.h"
#include "umbra/contract/prim/instance.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/device/pipeline/memory_estimate.h"

namespace umbra::device::pipeline {
namespace {

using ::testing::ElementsAre;
using ::umbra::base::quantity::Bytes;
using ::umbra::contract::metric::ByteRange;
using ::umbra::contract::metric::MemoryKind;
using ::umbra::contract::metric::RangeByKind;
using ::umbra::contract::prim::InstanceCount;
using ::umbra::contract::prim::MaterialId;
using ::umbra::contract::prim::PrototypeId;
using ::umbra::contract::prim::TextureId;

// The range of `minimum` to `maximum` bytes.
ByteRange Range(std::uint64_t minimum, std::uint64_t maximum) {
  return {.minimum = Bytes(minimum), .maximum = Bytes(maximum)};
}

// `range` as bytes of `kind` alone.
RangeByKind Of(MemoryKind kind, ByteRange range) {
  RangeByKind kinds;
  kinds.at(kind) = range;
  return kinds;
}

// A prototype shown once at `path`, of `bytes` points and structures.
PrimEstimate Mesh(std::uint32_t id, std::string_view path, ByteRange points,
                  ByteRange structures) {
  RangeByKind bytes = Of(MemoryKind::kPoints, points);
  bytes.at(MemoryKind::kStructures) = structures;
  return {
      .prim = PrototypeId{id},
      .path = std::string(path),
      .bytes = bytes,
      .users = {},
      .instances = InstanceCount(1),
      .triangles = std::nullopt,
  };
}

// An item of `bytes` of `kind`, used by `users`.
PrimEstimate Shared(PrimKey prim, std::string_view path, MemoryKind kind,
                    ByteRange bytes, std::vector<PrimKey> users) {
  return {
      .prim = prim,
      .path = std::string(path),
      .bytes = Of(kind, bytes),
      .users = std::move(users),
      .instances = InstanceCount(),
      .triangles = std::nullopt,
  };
}

// The child of `node`, of `tree`, named `path`. Fails the test when it has
// none.
const MemoryNode& Child(const MemoryTree& tree, const MemoryNode& node,
                        std::string_view path) {
  for (const NodeIndex child : node.children) {
    if (tree.at(child).path == path) {
      return tree.at(child);
    }
  }
  ADD_FAILURE() << node.path << " has no child " << path;
  return node;
}

// The paths of the children of `node`, of `tree`, in their order.
std::vector<std::string> ChildPaths(const MemoryTree& tree,
                                    const MemoryNode& node) {
  std::vector<std::string> paths;
  for (const NodeIndex child : node.children) {
    paths.push_back(tree.at(child).path);
  }
  return paths;
}

// Each node of the tree sums its own bytes and its children's: /World/A holds
// its mesh and those of its two children, /World the two of A and B's, and
// the root all four. The root and the bytes of no prim sum to the device's
// total.
TEST(BuildMemoryTreeTest, SumsEachLevel) {
  MemoryEstimate estimate;
  estimate.prims = {
      Mesh(0, "/World/A", Range(10, 10), Range(5, 9)),
      Mesh(1, "/World/A/x", Range(100, 100), Range(50, 90)),
      Mesh(2, "/World/A/y", Range(200, 200), Range(60, 80)),
      Mesh(3, "/World/B", Range(1000, 1000), Range(400, 700)),
  };
  estimate.unowned.at(MemoryKind::kFilms) = Range(64, 64);
  estimate.unowned.at(MemoryKind::kPaths) = Range(30, 60);

  const auto tree = BuildMemoryTree(estimate, {});

  ASSERT_TRUE(tree.has_value()) << tree.error().message();
  EXPECT_EQ(tree->root().path, "/");
  ASSERT_THAT(ChildPaths(*tree, tree->root()), ElementsAre("/World"));
  const MemoryNode& world = Child(*tree, tree->root(), "/World");
  EXPECT_THAT(ChildPaths(*tree, world), ElementsAre("/World/B", "/World/A"));
  const MemoryNode& a = Child(*tree, world, "/World/A");
  EXPECT_EQ(a.prim, PrimKey(PrototypeId{0}));
  EXPECT_EQ(a.bytes.at(MemoryKind::kPoints), Range(310, 310));
  EXPECT_EQ(a.bytes.at(MemoryKind::kStructures), Range(115, 179));
  EXPECT_EQ(a.bytes.total(), Range(425, 489));
  EXPECT_EQ(Child(*tree, a, "/World/A/x").bytes.total(), Range(150, 190));
  EXPECT_EQ(world.bytes.total(), Range(1825, 2189));
  EXPECT_EQ(tree->root().bytes.total(), Range(1825, 2189));
  EXPECT_EQ(tree->not_of_a_prim.kind, NodeKind::kNotOfAPrim);
  EXPECT_EQ(tree->not_of_a_prim.bytes, estimate.unowned);
  EXPECT_EQ(NameOf(tree->not_of_a_prim), "not of a prim");
  EXPECT_EQ(tree->ByKind(), estimate.ByKind());
  EXPECT_EQ(tree->ByKind().total(), Range(1919, 2313));
}

// A texture that the materials of /World/A/x and /World/A/y read counts once,
// at /World/A, their nearest common ancestor. Each material, used by one
// prim, counts under that prim.
TEST(BuildMemoryTreeTest, CountsASharedTextureOnceAtTheCommonAncestor) {
  MemoryEstimate estimate;
  estimate.prims = {
      Mesh(0, "/World/A/x", Range(100, 100), Range(0, 0)),
      Mesh(1, "/World/A/y", Range(100, 100), Range(0, 0)),
      Shared(MaterialId{0}, "/World/Looks/X", MemoryKind::kMaterials,
             Range(8, 8), {PrototypeId{0}}),
      Shared(MaterialId{1}, "/World/Looks/Y", MemoryKind::kMaterials,
             Range(8, 8), {PrototypeId{1}}),
      Shared(TextureId{0}, "/show/tex/wood.exr", MemoryKind::kTextures,
             Range(4096, 4096), {MaterialId{0}, MaterialId{1}}),
  };

  const auto tree = BuildMemoryTree(estimate, {});

  ASSERT_TRUE(tree.has_value()) << tree.error().message();
  const MemoryNode& a =
      Child(*tree, Child(*tree, tree->root(), "/World"), "/World/A");
  EXPECT_THAT(ChildPaths(*tree, a),
              ElementsAre("/show/tex/wood.exr", "/World/A/x", "/World/A/y"));
  const MemoryNode& wood = Child(*tree, a, "/show/tex/wood.exr");
  EXPECT_EQ(wood.kind, NodeKind::kPlaced);
  EXPECT_EQ(wood.prim, PrimKey(TextureId{0}));
  EXPECT_EQ(wood.bytes.total(), Range(4096, 4096));
  EXPECT_EQ(wood.users, contract::metric::PrimCount(2));
  EXPECT_TRUE(wood.named.empty());
  EXPECT_EQ(NoteOf(wood), "shared by 2 prims");
  const MemoryNode& x = Child(*tree, a, "/World/A/x");
  EXPECT_THAT(ChildPaths(*tree, x), ElementsAre("/World/Looks/X"));
  EXPECT_EQ(NoteOf(Child(*tree, x, "/World/Looks/X")), "");
  EXPECT_EQ(a.bytes.total(), Range(4312, 4312));
  EXPECT_THAT(ChildPaths(*tree, Child(*tree, tree->root(), "/World")),
              ElementsAre("/World/A"));
}

// A material bound across the stage's top prims counts at the root, and
// names three of its four users. One bound under the default prim names its
// users too.
TEST(BuildMemoryTreeTest, NamesUpToThreeUsersAtTheRootOrTheDefaultPrim) {
  MemoryEstimate estimate;
  estimate.prims = {
      Mesh(0, "/World/A", Range(1, 1), Range(0, 0)),
      Mesh(1, "/World/B", Range(1, 1), Range(0, 0)),
      Mesh(2, "/Props/C", Range(1, 1), Range(0, 0)),
      Mesh(3, "/Props/D", Range(1, 1), Range(0, 0)),
      Shared(MaterialId{0}, "/Looks/Paint", MemoryKind::kMaterials,
             Range(16, 16),
             {PrototypeId{0}, PrototypeId{1}, PrototypeId{2}, PrototypeId{3}}),
      Shared(MaterialId{1}, "/Looks/Chrome", MemoryKind::kMaterials,
             Range(16, 16), {PrototypeId{0}, PrototypeId{1}}),
      Shared(MaterialId{2}, "/Looks/Rubber", MemoryKind::kMaterials,
             Range(16, 16), {PrototypeId{2}, PrototypeId{3}}),
  };
  const StagePaths stage{.default_prim = "/World", .places = {}};

  const auto tree = BuildMemoryTree(estimate, stage);

  ASSERT_TRUE(tree.has_value()) << tree.error().message();
  const MemoryNode& paint = Child(*tree, tree->root(), "/Looks/Paint");
  EXPECT_THAT(paint.named, ElementsAre("/World/A", "/World/B", "/Props/C"));
  EXPECT_EQ(NoteOf(paint),
            "shared by 4 prims: /World/A, /World/B, /Props/C and 1 more");
  EXPECT_EQ(NoteOf(Child(*tree, Child(*tree, tree->root(), "/World"),
                         "/Looks/Chrome")),
            "shared by 2 prims: /World/A, /World/B");
  EXPECT_EQ(NoteOf(Child(*tree, Child(*tree, tree->root(), "/Props"),
                         "/Looks/Rubber")),
            "shared by 2 prims");
  EXPECT_THAT(ChildPaths(*tree, tree->root()),
              ElementsAre("/Props", "/World", "/Looks/Paint"));
}

// A prototype shown 10000 times under /World/Forest counts its geometry once
// there, with its instances, and its own path gets no node of the stage.
TEST(BuildMemoryTreeTest, CountsAPrototypeOnceWithItsInstances) {
  MemoryEstimate estimate;
  PrimEstimate tree_mesh =
      Mesh(0, "/Prototypes/Tree", Range(1 << 20, 1 << 20), Range(1, 2));
  tree_mesh.instances = InstanceCount(10000);
  tree_mesh.triangles = contract::metric::TriangleCount(50000);
  tree_mesh.bytes.at(MemoryKind::kInstances) = Range(640000, 640000);
  estimate.prims = {tree_mesh,
                    Mesh(1, "/World/Ground", Range(10, 10), Range(0, 0))};
  StagePaths stage{.default_prim = "/World", .places = {}};
  PrimPlaces& forest = stage.places.emplace_back(
      PrimPlaces{.prim = PrototypeId{0}, .places = {}});
  for (int instance = 0; instance < 10000; ++instance) {
    forest.places.Add(std::format("/World/Forest/Tree_{}", instance));
  }

  const auto tree = BuildMemoryTree(estimate, stage);

  ASSERT_TRUE(tree.has_value()) << tree.error().message();
  const MemoryNode& world = Child(*tree, tree->root(), "/World");
  EXPECT_THAT(ChildPaths(*tree, tree->root()), ElementsAre("/World"));
  const MemoryNode& at_forest = Child(*tree, world, "/World/Forest");
  ASSERT_THAT(ChildPaths(*tree, at_forest), ElementsAre("/Prototypes/Tree"));
  const MemoryNode& node = tree->at(at_forest.children.front());
  EXPECT_EQ(node.kind, NodeKind::kPlaced);
  EXPECT_EQ(node.instances, InstanceCount(10000));
  EXPECT_EQ(node.triangles, contract::metric::TriangleCount(50000));
  EXPECT_EQ(node.bytes, tree_mesh.bytes);
  EXPECT_TRUE(node.named.empty());
  EXPECT_EQ(NoteOf(node), "10000 instances");
  EXPECT_EQ(at_forest.bytes, tree_mesh.bytes);
  EXPECT_EQ(tree->ByKind(), estimate.ByKind());
}

// The places of a prototype sum up the paths of its instances: their nearest
// common ancestor, and the first three.
TEST(PlacesTest, SumsUpThePathsOfInstances) {
  Places places;
  EXPECT_EQ(places.ancestor(), "");
  for (const std::string_view path :
       {"/World/AB/x", "/World/AB/y", "/World/AC", "/World/AC/z"}) {
    places.Add(path);
  }

  EXPECT_EQ(places.ancestor(), "/World");
  EXPECT_THAT(places.named(),
              ElementsAre("/World/AB/x", "/World/AB/y", "/World/AC"));
  Places across;
  across.Add("/A/x");
  across.Add("/B");
  EXPECT_EQ(across.ancestor(), "/");
}

// Of eight children of /World, the five largest are shown, and so is the
// sixth, which reaches 1% of the total. The two smallest fold into the rest
// of /World. Every sum stays whole.
TEST(CutForDisplayTest, FoldsTheSmallChildrenIntoTheRest) {
  MemoryEstimate estimate;
  constexpr std::array<std::uint64_t, 8> kSizes = {5000, 4000, 3000, 2000,
                                                   1000, 900,  10,   9};
  for (std::uint32_t child = 0; child < kSizes.size(); ++child) {
    estimate.prims.push_back(Mesh(child, std::format("/World/c{}", child),
                                  Range(kSizes.at(child), kSizes.at(child)),
                                  Range(0, 0)));
  }
  estimate.unowned.at(MemoryKind::kFilms) = Range(90, 90);
  const auto tree = BuildMemoryTree(estimate, {});
  ASSERT_TRUE(tree.has_value()) << tree.error().message();

  const MemoryTree cut = CutForDisplay(*tree);

  const MemoryNode& world = Child(cut, cut.root(), "/World");
  EXPECT_THAT(ChildPaths(cut, world),
              ElementsAre("/World/c0", "/World/c1", "/World/c2", "/World/c3",
                          "/World/c4", "/World/c5", "/World"));
  const MemoryNode& rest = cut.at(world.children.back());
  EXPECT_EQ(rest.kind, NodeKind::kRest);
  EXPECT_EQ(NameOf(rest), "the rest of /World");
  EXPECT_EQ(rest.folded, NodeCount(2));
  EXPECT_EQ(rest.bytes.total(), Range(19, 19));
  RangeByKind children;
  for (const NodeIndex child : world.children) {
    children += cut.at(child).bytes;
  }
  EXPECT_EQ(children, world.bytes);
  EXPECT_EQ(world.bytes.total(), Range(15919, 15919));
  EXPECT_EQ(cut.ByKind(), estimate.ByKind());
}

// A small child of a large node is shown, as one of its largest. Its own
// children reach no share, and fold.
TEST(CutForDisplayTest, FoldsTheChildrenOfANodeBelowTheShare) {
  MemoryEstimate estimate;
  estimate.prims = {Mesh(0, "/World/big", Range(10000, 10000), Range(0, 0)),
                    Mesh(1, "/World/tiny/a", Range(50, 50), Range(0, 0)),
                    Mesh(2, "/World/tiny/b", Range(40, 40), Range(0, 0))};
  const auto tree = BuildMemoryTree(estimate, {});
  ASSERT_TRUE(tree.has_value()) << tree.error().message();

  const MemoryTree cut = CutForDisplay(*tree);

  const MemoryNode& world = Child(cut, cut.root(), "/World");
  EXPECT_THAT(ChildPaths(cut, world), ElementsAre("/World/big", "/World/tiny"));
  const MemoryNode& tiny = Child(cut, world, "/World/tiny");
  EXPECT_THAT(ChildPaths(cut, tiny), ElementsAre("/World/tiny"));
  EXPECT_EQ(NameOf(cut.at(tiny.children.front())), "the rest of /World/tiny");
  EXPECT_EQ(cut.at(tiny.children.front()).bytes.total(), Range(90, 90));
}

// The tree of the estimated scene, with bytes given to each prim: the noise
// texture, which both materials and the dome read, counts at /World, shared
// by 3 prims, and the tree sums to the estimate's total.
TEST(BuildMemoryTreeTest, SumsToTheTotalOfAWholeScene) {
  const testing::EstimatedScene scene;
  auto estimate = ListPrims(scene.changes());
  ASSERT_TRUE(estimate.has_value()) << estimate.error().message();
  std::uint64_t bytes = 1;
  for (PrimEstimate& prim : estimate->prims) {
    prim.bytes.at(MemoryKind::kPoints) = Range(bytes, 2 * bytes);
    bytes *= 3;
  }
  estimate->unowned.at(MemoryKind::kPaths) = Range(7, 70);

  const auto tree = BuildMemoryTree(*estimate, {});

  ASSERT_TRUE(tree.has_value()) << tree.error().message();
  const MemoryNode& world = Child(*tree, tree->root(), "/World");
  const MemoryNode& noise = Child(*tree, world, "/tex/noise.exr");
  EXPECT_EQ(NoteOf(noise), "shared by 3 prims");
  EXPECT_EQ(Child(*tree, world, "/World/Ground").triangles,
            contract::metric::TriangleCount(
                testing::EstimatedScene::kGroundTriangles));
  EXPECT_EQ(tree->ByKind(), estimate->ByKind());
  EXPECT_EQ(tree->ByKind().total(), estimate->ByKind().total());
}

// A place that is not an absolute path, or of a prim that the estimate has
// not, is refused.
TEST(BuildMemoryTreeTest, RefusesAWrongPlace) {
  MemoryEstimate estimate;
  estimate.prims = {Mesh(0, "/World/A", Range(1, 1), Range(0, 0))};
  StagePaths relative;
  relative.places.push_back({.prim = PrototypeId{0}, .places = {}});
  relative.places.back().places.Add("World/A");
  StagePaths unknown;
  unknown.places.push_back({.prim = PrototypeId{5}, .places = {}});
  unknown.places.back().places.Add("/World/A");

  for (const StagePaths& stage : {relative, unknown}) {
    const auto tree = BuildMemoryTree(estimate, stage);
    ASSERT_FALSE(tree.has_value());
    EXPECT_EQ(tree.error().code(), base::core::ErrorCode::kInvalidArgument);
  }
}

}  // namespace
}  // namespace umbra::device::pipeline
