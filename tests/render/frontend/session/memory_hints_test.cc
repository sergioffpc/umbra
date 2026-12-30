// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the hints of a check of memory
// (include/umbra/render/frontend/session/memory_hints.h). They check that:
//
// - a diced mesh that takes half a frame which does not fit gives a hint,
//   with the dicing rate that makes the frame fit;
// - no dicing hint comes of a frame that fits, of a mesh that takes a small
//   share, or of one whose dicing cannot save enough;
// - a texture far larger than the pixels it covers gives a hint, with the
//   size that shows the same;
// - no texture hint comes of a texture that covers as many pixels as it has
//   texels, of one that takes a small share, or of a frame that fits.

#include "umbra/render/frontend/session/memory_hints.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/metric/frame_counts.h"
#include "umbra/contract/metric/hints.h"
#include "umbra/contract/prim/instance.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/device/pipeline/memory_check.h"
#include "umbra/device/pipeline/memory_estimate.h"
#include "umbra/device/pipeline/memory_tree.h"
#include "umbra/render/frontend/session/frame_estimate.h"
#include "umbra/render/frontend/subdivision/dicing.h"

namespace umbra::render::frontend::session {
namespace {

using ::umbra::base::quantity::Bytes;
using ::umbra::base::quantity::kGiB;
using ::umbra::contract::metric::ByteRange;
using ::umbra::contract::metric::TriangleCount;
using ::umbra::render::frontend::subdivision::Pixels;

// `gib` GiB, exactly.
ByteRange GiB(std::uint64_t gib) {
  return ByteRange::Exactly(Bytes(kGiB.Value() * gib));
}

// A frame of `total` GiB on two GPUs of `capacity` GiB.
MemoryShortfall Frame(std::uint64_t total, std::uint64_t capacity) {
  return {
      .devices = "gpu0, gpu1",
      .bytes = GiB(total),
      .capacity = Bytes(kGiB.Value() * capacity),
      .label = "frame 1001",
  };
}

// The trees, diced at 1 pixel, of `gib` GiB.
DicedMesh Trees(std::uint64_t gib) {
  return {.path = "/World/Trees",
          .bytes = GiB(gib),
          .triangles = TriangleCount(40000000)};
}

// A frame of 20 GiB does not fit 16 GiB, and the trees take 10 GiB of it. A
// rate of 1.3 keeps 59% of their triangles, which saves the 4 GiB too many.
TEST(MemoryHintsTest, DicedMeshThatTakesHalfTheFrameGivesAHint) {
  const std::vector<DicedMesh> meshes = {Trees(10)};

  const std::optional<contract::metric::Hint> hint =
      DicingHint(Frame(20, 16), meshes, Pixels<double>(1.0));

  ASSERT_TRUE(hint.has_value());
  EXPECT_EQ(hint->rule, "dicing-rate");
  EXPECT_EQ(hint->device, "gpu0, gpu1");
  EXPECT_EQ(hint->finding,
            "/World/Trees takes 10 GiB of the 20 GiB that frame 1001 takes on "
            "gpu0, gpu1, in 40000000 triangles diced at 1 px.");
  EXPECT_EQ(hint->remedy,
            "Set umbra:dicingRate to 1.3 on the RenderSettings prim. Its "
            "triangles fall to about 59%, and the frame fits 16 GiB.");
}

// The dicing rule stays quiet when the frame fits, when the mesh takes less
// than a quarter of it, and when even a rate four times as coarse saves too
// little.
TEST(MemoryHintsTest, DicingHintNeedsOneCause) {
  const std::vector<DicedMesh> large = {Trees(10)};
  const std::vector<DicedMesh> small = {Trees(4)};
  const Pixels<double> rate(1.0);

  EXPECT_FALSE(DicingHint(Frame(20, 24), large, rate).has_value());
  EXPECT_FALSE(DicingHint(Frame(20, 16), small, rate).has_value());
  EXPECT_FALSE(DicingHint(Frame(20, 8), large, rate).has_value());
  EXPECT_FALSE(DicingHint(Frame(20, 16), {}, rate).has_value());
}

// A texture of 16384 texels across covers 300 pixels across, and takes 9 GiB
// of a frame of 24 GiB on 16 GiB. One of 512 texels shows the same.
TEST(MemoryHintsTest, TextureFarLargerThanItsPixelsGivesAHint) {
  const std::vector<TextureFigures> textures = {{
      .path = "/show/tex/bricks.exr",
      .bytes = GiB(9),
      .texels = TexelCount(16384),
      .covered = Pixels<double>(300.0),
  }};

  const std::optional<contract::metric::Hint> hint =
      TextureSizeHint(Frame(24, 16), textures);

  ASSERT_TRUE(hint.has_value());
  EXPECT_EQ(hint->rule, "texture-size");
  EXPECT_EQ(hint->finding,
            "/show/tex/bricks.exr is 16384 texels across, and covers about "
            "300 px across in frame 1001.");
  EXPECT_EQ(hint->remedy,
            "A texture of 512 texels across shows the same, and takes 8.99 "
            "GiB less.");
}

// The texture rule stays quiet when the texture covers as many pixels as it
// has texels, when it takes less than a tenth of the frame, and when the
// frame fits.
TEST(MemoryHintsTest, TextureHintNeedsOneCause) {
  const TextureFigures bricks = {
      .path = "/show/tex/bricks.exr",
      .bytes = GiB(9),
      .texels = TexelCount(16384),
      .covered = Pixels<double>(300.0),
  };
  TextureFigures close = bricks;
  close.covered = Pixels<double>(8000.0);
  TextureFigures small = bricks;
  small.bytes = GiB(2);

  EXPECT_FALSE(TextureSizeHint(Frame(24, 16), {{close}}).has_value());
  EXPECT_FALSE(TextureSizeHint(Frame(24, 23), {{small}}).has_value());
  EXPECT_FALSE(TextureSizeHint(Frame(24, 32), {{bricks}}).has_value());
}

// The trees of a check: /World/Trees, a diced mesh of 10 GiB, in a frame of
// 20 GiB with 10 GiB of films.
device::pipeline::MemoryTree CheckedTree() {
  contract::metric::RangeByKind points;
  points.at(contract::metric::MemoryKind::kPoints) = GiB(10);
  device::pipeline::MemoryEstimate estimate;
  estimate.prims.push_back({
      .prim = contract::prim::PrototypeId{0},
      .path = "/World/Trees",
      .bytes = points,
      .users = {},
      .instances = contract::prim::InstanceCount(1),
      .triangles = TriangleCount(40000000),
  });
  estimate.unowned.at(contract::metric::MemoryKind::kFilms) = GiB(10);
  auto tree = device::pipeline::BuildMemoryTree(estimate, {});
  EXPECT_TRUE(tree.has_value());
  return tree.has_value() ? *std::move(tree) : device::pipeline::MemoryTree{};
}

// A check gives the dicing hint of the group that does not fit, from the
// diced mesh of its tree, once however many groups share it, and none of the
// group that fits.
TEST(MemoryHintsTest, CheckGivesTheHintOfEachGroupThatMayNotFit) {
  const auto device = [](std::string_view name, std::uint64_t capacity) {
    return device::pipeline::CheckedDevice{
        .name = std::string(name),
        .kind = contract::metric::DeviceKind::kGpu,
        .capacity = Bytes(kGiB.Value() * capacity),
        .frames = {CheckedTree()},
    };
  };
  const std::vector<FrameEstimate> frames = {{
      .devices = {},
      .stage = {},
      .diced = {"/World/Trees"},
      .dicing_rate = Pixels<double>(1.0),
  }};
  const std::vector<std::string> names = {"frame 1001"};

  const std::vector<device::pipeline::CheckedDevice> small = {
      device("gpu0", 16), device("gpu1", 16), device("gpu2", 64)};
  const std::vector<contract::metric::Hint> hints =
      CheckHints(device::pipeline::GroupDevices(small), small, frames, names);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.front().device, "gpu0, gpu1");
  EXPECT_TRUE(hints.front().finding.contains("frame 1001"))
      << hints.front().finding;

  const std::vector<device::pipeline::CheckedDevice> large = {
      device("gpu0", 64)};
  EXPECT_TRUE(
      CheckHints(device::pipeline::GroupDevices(large), large, frames, names)
          .empty());
}

}  // namespace
}  // namespace umbra::render::frontend::session
