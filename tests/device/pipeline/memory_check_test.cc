// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the verdicts of a check and of their text
// (include/umbra/device/pipeline/memory_check.h). They check that:
//
// - a group of two devices that the frame does not fit shows one line, with
//   the bytes too many, and its tree under it;
// - a device that cannot tell names the kind whose range decides it;
// - a device that fits shows its line alone;
// - a device that knows no capacity gets no verdict;
// - a tree merged over two frames keeps each node's largest range, and says
//   which frame it was;
// - devices of different capacities are different groups.

#include "umbra/device/pipeline/memory_check.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/metric/frame_counts.h"
#include "umbra/contract/prim/instance.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/device/pipeline/memory_estimate.h"
#include "umbra/device/pipeline/memory_tree.h"

namespace umbra::device::pipeline {
namespace {

using ::umbra::base::quantity::Bytes;
using ::umbra::base::quantity::FrameIndex;
using ::umbra::base::quantity::kGiB;
using ::umbra::contract::metric::ByteRange;
using ::umbra::contract::metric::DeviceKind;
using ::umbra::contract::metric::MemoryKind;
using ::umbra::contract::metric::RangeByKind;
using ::umbra::contract::metric::TriangleCount;
using ::umbra::contract::prim::InstanceCount;
using ::umbra::contract::prim::PrototypeId;

// `minimum` to `maximum` GiB.
ByteRange GiB(std::uint64_t minimum, std::uint64_t maximum) {
  return {.minimum = Bytes(kGiB.Value() * minimum),
          .maximum = Bytes(kGiB.Value() * maximum)};
}

// A mesh shown once at `path`, of `points` and `structures`.
PrimEstimate Mesh(std::uint32_t id, std::string_view path, ByteRange points,
                  ByteRange structures = {},
                  std::optional<TriangleCount> triangles = std::nullopt) {
  RangeByKind bytes;
  bytes.at(MemoryKind::kPoints) = points;
  bytes.at(MemoryKind::kStructures) = structures;
  return {
      .prim = PrototypeId{id},
      .path = std::string(path),
      .bytes = bytes,
      .users = {},
      .instances = InstanceCount(1),
      .triangles = triangles,
  };
}

// The tree of `prims`, with `films` of no prim.
MemoryTree TreeOf(std::vector<PrimEstimate> prims, ByteRange films = {}) {
  MemoryEstimate estimate;
  estimate.prims = std::move(prims);
  estimate.unowned.at(MemoryKind::kFilms) = films;
  auto tree = BuildMemoryTree(estimate, {});
  EXPECT_TRUE(tree.has_value());
  return tree.has_value() ? *std::move(tree) : MemoryTree{};
}

// A device named `name` of `capacity` GiB, or of none, with `frames`.
CheckedDevice Device(std::string_view name, DeviceKind kind,
                     std::optional<std::uint64_t> capacity,
                     std::vector<MemoryTree> frames) {
  return {
      .name = std::string(name),
      .kind = kind,
      .capacity = capacity.has_value()
                      ? std::optional<Bytes>(Bytes(kGiB.Value() * *capacity))
                      : std::nullopt,
      .frames = std::move(frames),
  };
}

// The frames' names of a check of one frame.
constexpr std::array<std::string_view, 1> kOneFrame = {"frame 1"};

// The text of `devices`, checked over the frames `names`.
std::string TextOf(const std::vector<CheckedDevice>& devices,
                   std::span<const std::string_view> names = kOneFrame) {
  const std::vector<std::string> frames(names.begin(), names.end());
  return CheckText(GroupDevices(devices), frames);
}

// Two GPUs of 16 GiB, which a frame of 20 GiB does not fit, share one line.
// The tree under it shows /World, its two meshes, and the films of no prim.
TEST(MemoryCheckTest, GroupThatDoesNotFitShowsItsTree) {
  const MemoryTree tree =
      TreeOf({Mesh(0, "/World/Facade", GiB(12, 12)),
              Mesh(1, "/World/Trees", GiB(6, 6), {}, TriangleCount(1000))},
             GiB(2, 2));
  const std::vector<CheckedDevice> devices = {
      Device("gpu0", DeviceKind::kGpu, 16, {tree}),
      Device("gpu1", DeviceKind::kGpu, 16, {tree}),
  };

  const std::vector<DeviceGroup> groups = GroupDevices(devices);
  ASSERT_EQ(groups.size(), 1U);
  EXPECT_EQ(groups.front().judgment.verdict, Verdict::kDoesNotFit);
  EXPECT_FALSE(HasFittingGroup(groups));
  EXPECT_EQ(TextOf(devices),
            "gpu0, gpu1: it does not fit. 20 GiB, of 16 GiB each: 4 GiB too "
            "much.\n"
            "\n"
            "  18 GiB  /World\n"
            "  12 GiB  ├── Facade\n"
            "   6 GiB  └── Trees      1000 triangles\n"
            "   2 GiB  not of a prim  films 2 GiB\n");
}

// A device of 16 GiB cannot tell of a frame of 12 to 18 GiB. The structures'
// range is the widest, so the line names it.
TEST(MemoryCheckTest, GroupThatCannotTellNamesTheKind) {
  const MemoryTree tree =
      TreeOf({Mesh(0, "/World/Car", GiB(10, 10), GiB(2, 8))});
  const std::vector<CheckedDevice> devices = {
      Device("cpu0", DeviceKind::kCpu, 16, {tree}),
  };

  const std::vector<DeviceGroup> groups = GroupDevices(devices);
  ASSERT_EQ(groups.size(), 1U);
  EXPECT_EQ(groups.front().judgment.verdict, Verdict::kCannotTell);
  EXPECT_EQ(groups.front().judgment.deciding, MemoryKind::kStructures);
  EXPECT_EQ(TextOf(devices),
            "cpu0: it cannot tell. 12 – 18 GiB, of 16 GiB: structures take "
            "2 – 8 GiB, and decide it.\n"
            "\n"
            "  12 – 18 GiB  /World\n"
            "  12 – 18 GiB  └── Car\n");
}

// A device that fits the frame shows its line alone, and the check has a
// device that fits.
TEST(MemoryCheckTest, GroupThatFitsShowsItsLineAlone) {
  const std::vector<CheckedDevice> devices = {
      Device("cpu0", DeviceKind::kCpu, 16,
             {TreeOf({Mesh(0, "/World/Box", GiB(1, 1))})}),
  };

  EXPECT_TRUE(HasFittingGroup(GroupDevices(devices)));
  EXPECT_EQ(TextOf(devices), "cpu0: it fits. 1 GiB, of 16 GiB.\n");
}

// A device that knows no capacity gets no verdict, and its tree.
TEST(MemoryCheckTest, DeviceWithoutCapacityGetsNoVerdict) {
  const std::vector<CheckedDevice> devices = {
      Device("cpu0", DeviceKind::kCpu, std::nullopt,
             {TreeOf({Mesh(0, "/World/Box", GiB(1, 1))})}),
  };

  EXPECT_FALSE(HasFittingGroup(GroupDevices(devices)));
  EXPECT_EQ(TextOf(devices),
            "cpu0: its memory is unknown. 1 GiB.\n"
            "\n"
            "  1 GiB  /World\n"
            "  1 GiB  └── Box\n");
}

// Over two frames, the ball grows from 1 to 2 GiB and the floor stays at
// 3 GiB. The merged tree keeps the ball of the second frame and the floor of
// the first, and the line judges the second frame, the larger.
TEST(MemoryCheckTest, MergedFramesKeepEachNodesLargestRange) {
  const std::vector<MemoryTree> frames = {
      TreeOf({Mesh(0, "/World/Ball", GiB(1, 1)),
              Mesh(1, "/World/Floor", GiB(3, 3))}),
      TreeOf({Mesh(0, "/World/Ball", GiB(2, 2)),
              Mesh(1, "/World/Floor", GiB(3, 3))}),
  };

  const MemoryTree merged = MergeFrames(frames);
  ASSERT_EQ(merged.nodes.size(), 4U);
  const MemoryNode& world = merged.at(merged.root().children.front());
  ASSERT_EQ(world.children.size(), 2U);
  const MemoryNode& floor = merged.at(world.children.at(0));
  const MemoryNode& ball = merged.at(world.children.at(1));
  EXPECT_EQ(floor.path, "/World/Floor");
  EXPECT_EQ(floor.frame, FrameIndex(0));
  EXPECT_EQ(ball.bytes.total(), GiB(2, 2));
  EXPECT_EQ(ball.frame, FrameIndex(1));

  constexpr std::array<std::string_view, 2> kNames = {"frame 1", "frame 2"};
  EXPECT_EQ(TextOf({Device("gpu0", DeviceKind::kGpu, 4, frames)}, kNames),
            "gpu0: it does not fit in frame 2. 5 GiB, of 4 GiB: 1 GiB too "
            "much.\n"
            "\n"
            "  5 GiB  /World     in frame 2\n"
            "  3 GiB  ├── Floor  in frame 1\n"
            "  2 GiB  └── Ball   in frame 2\n");
}

// A row under a parent shows what tells it apart: the rest of a path under
// the parent's, "the rest" for the nodes folded into one, and "…/" and the
// last name of a long path elsewhere, as Hydra names a native instance's
// prototype. A long path at the top, as a texture's file, shows its last name
// too.
TEST(MemoryCheckTest, RowsShowTheirNameUnderTheirParent) {
  const std::string prototype =
      "/UsdNiPropagatedPrototypes/Primvars3682c1fa04a28a06/__Prototype_213/"
      "UsdNiPrototype/GEO/Plates";
  const std::string texture =
      "/scenes/shot010/textures/surfacing/bricks/bricks_diffuse_16k.tx";
  PrimEstimate bricks = Mesh(7, texture, GiB(1, 1));
  bricks.prim = contract::prim::TextureId{0};
  std::vector<PrimEstimate> prims = {Mesh(0, prototype, GiB(8, 8)), bricks};
  for (std::uint32_t small = 1; small <= 6; ++small) {
    prims.push_back(Mesh(small, std::format("/World/Props/Cup_{}", small),
                         {.minimum = Bytes(1), .maximum = Bytes(1)}));
  }
  MemoryEstimate estimate;
  estimate.prims = std::move(prims);
  Places places;
  places.Add("/World/Roof");
  StagePaths stage{.default_prim = "/World", .places = {}};
  stage.places.push_back({.prim = PrototypeId{0}, .places = places});
  const auto tree = BuildMemoryTree(estimate, stage);
  ASSERT_TRUE(tree.has_value());

  const std::string text =
      TextOf({Device("gpu0", DeviceKind::kGpu, 4, {*tree})});

  EXPECT_TRUE(text.contains("├── Roof")) << text;
  EXPECT_TRUE(text.contains("└── …/Plates")) << text;
  EXPECT_TRUE(text.contains("└── the rest")) << text;
  EXPECT_FALSE(text.contains(prototype)) << text;
  EXPECT_TRUE(text.contains("  …/bricks_diffuse_16k.tx")) << text;
  EXPECT_FALSE(text.contains(texture)) << text;
}

// A range is one number when it is exact, or when its ends are written alike,
// and its unit is written once when both ends share it.
TEST(MemoryCheckTest, RangeIsWrittenOnceWhenItsEndsAreAlike) {
  const Bytes mib(std::uint64_t{1} << 20U);
  EXPECT_EQ(RangeText(GiB(2, 2)), "2 GiB");
  EXPECT_EQ(RangeText({.minimum = Bytes(mib.Value() * 327),
                       .maximum = Bytes(mib.Value() * 327 + 1024)}),
            "327 MiB");
  EXPECT_EQ(RangeText({.minimum = Bytes(mib.Value() * 512), .maximum = kGiB}),
            "512 MiB – 1 GiB");
  EXPECT_EQ(RangeText(GiB(1, 2)), "1 – 2 GiB");
}

// Devices of two capacities are two groups, in the order of the devices.
TEST(MemoryCheckTest, DevicesOfDifferentCapacitiesAreDifferentGroups) {
  const MemoryTree tree = TreeOf({Mesh(0, "/World/Box", GiB(1, 1))});
  const std::vector<CheckedDevice> devices = {
      Device("gpu0", DeviceKind::kGpu, 8, {tree}),
      Device("cpu0", DeviceKind::kCpu, 64, {tree}),
      Device("gpu1", DeviceKind::kGpu, 8, {tree}),
  };

  EXPECT_EQ(TextOf(devices),
            "gpu0, gpu1: it fits. 1 GiB, of 8 GiB each.\n"
            "\n"
            "cpu0: it fits. 1 GiB, of 64 GiB.\n");
}

}  // namespace
}  // namespace umbra::device::pipeline
