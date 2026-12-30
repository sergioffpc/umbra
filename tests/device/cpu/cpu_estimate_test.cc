// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a CPU device estimates a frame's memory without a commit
// (src/device/cpu/estimate.h). They check that:
//
// - what the device holds once it has committed the frame and rendered its
//   product lies within the estimate, kind by kind, and equals it where the
//   estimate is one number;
// - a texture that two materials read is estimated once, with both of them
//   as its users;
// - the estimate leaves what the device holds as it was, before a commit and
//   after one.
//
// The scene is that of tests/device/pipeline/estimated_scene.h.

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <variant>

#include "../pipeline/estimated_scene.h"
#include "umbra/base/bridge/embree/embree.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/pipeline/memory_estimate.h"

namespace umbra::device::cpu {
namespace {

using ::umbra::device::pipeline::testing::EstimatedScene;

// Renders the product of `scene` on `device`, which holds the scene.
void RenderOn(CpuDevice& device, EstimatedScene& scene) {
  contract::pass::ImageTileCounter passes(scene.frame().samples_per_pixel);
  contract::film::HostFilm film;
  contract::pass::BatchLog unrecorded;
  const auto rendered = device.Render(scene.frame(), passes, film, unrecorded);
  ASSERT_TRUE(rendered.has_value()) << rendered.error().message();
}

// The device estimates the frame, then commits it and renders its product. A
// commit of no change then counts all that it holds, the film and the paths
// with the rest. Each kind lies within the estimate. The copies, the tables,
// the film and the paths are known to the byte. The BVHs and the lists that
// grow are ranges.
TEST(CpuEstimateTest, HoldsWithinTheEstimateOnceCommittedAndRendered) {
  const auto embree = base::bridge::embree::Initialize();
  ASSERT_TRUE(embree.has_value()) << embree.error().message();
  EstimatedScene scene;
  CpuDevice device(base::identity::NumaNode{0});
  const std::array products = {scene.frame()};

  const auto estimate = device.EstimateMemory(scene.changes(), products);

  ASSERT_TRUE(estimate.has_value()) << estimate.error().message();
  ASSERT_TRUE(device.Commit(scene.changes()).has_value());
  RenderOn(device, scene);
  ASSERT_TRUE(device.Commit(scene.unchanged()).has_value());
  pipeline::testing::ExpectHeldWithin(*estimate,
                                      device.last_commit().held_by_kind);
  using enum contract::metric::MemoryKind;
  const contract::metric::RangeByKind kinds = estimate->ByKind();
  for (const contract::metric::MemoryKind kind :
       {kPoints, kIndices, kPrimvars, kMaterials, kCameras, kTextures, kFilms,
        kPaths, kGuiding}) {
    EXPECT_TRUE(kinds.at(kind).IsExact())
        << contract::metric::kMemoryKindNames.at(std::to_underlying(kind));
  }
  EXPECT_FALSE(kinds.at(kStructures).IsExact());
  EXPECT_GT(kinds.at(kFilms).minimum, base::quantity::Bytes());
  EXPECT_GT(kinds.at(kPaths).minimum, base::quantity::Bytes());
  EXPECT_TRUE(estimate->capacity.has_value());
}

// The texture is one entry of the estimate, with its bytes, and the two
// materials and the dome that read it as its users. No other entry has the
// bytes of a texture.
TEST(CpuEstimateTest, EstimatesASharedTextureOnceWithItsUsers) {
  const auto embree = base::bridge::embree::Initialize();
  ASSERT_TRUE(embree.has_value()) << embree.error().message();
  const EstimatedScene scene;
  CpuDevice device(base::identity::NumaNode{0});

  const auto estimate = device.EstimateMemory(scene.changes(), {});

  ASSERT_TRUE(estimate.has_value()) << estimate.error().message();
  using enum contract::metric::MemoryKind;
  std::size_t textures = 0;
  for (const pipeline::PrimEstimate& prim : estimate->prims) {
    if (std::holds_alternative<contract::prim::TextureId>(prim.prim)) {
      ++textures;
      EXPECT_GT(prim.bytes.at(kTextures).minimum, base::quantity::Bytes());
      EXPECT_THAT(
          prim.users,
          testing::ElementsAre(pipeline::PrimKey(contract::prim::MaterialId{0}),
                               pipeline::PrimKey(contract::prim::MaterialId{1}),
                               pipeline::PrimKey(contract::prim::LightId{1})));
    } else {
      EXPECT_EQ(prim.bytes.at(kTextures), contract::metric::ByteRange())
          << prim.path;
    }
  }
  EXPECT_EQ(textures, 1U);
}

// An estimate before the first commit leaves the device holding nothing. One
// after a commit leaves its figures as they were, and the next commit of no
// change counts the same copies.
TEST(CpuEstimateTest, LeavesWhatTheDeviceHoldsAsItWas) {
  const auto embree = base::bridge::embree::Initialize();
  ASSERT_TRUE(embree.has_value()) << embree.error().message();
  const EstimatedScene scene;
  CpuDevice device(base::identity::NumaNode{0});

  ASSERT_TRUE(device.EstimateMemory(scene.changes(), {}).has_value());
  const contract::metric::CommitFigures before = device.last_commit();
  ASSERT_TRUE(device.Commit(scene.changes()).has_value());
  const contract::metric::CommitFigures committed = device.last_commit();
  ASSERT_TRUE(device.EstimateMemory(scene.changes(), {}).has_value());
  const contract::metric::CommitFigures estimated = device.last_commit();
  ASSERT_TRUE(device.Commit(scene.unchanged()).has_value());

  EXPECT_EQ(before.held_bytes, base::quantity::Bytes());
  EXPECT_EQ(estimated.held_bytes, committed.held_bytes);
  EXPECT_EQ(estimated.held_by_kind.bytes, committed.held_by_kind.bytes);
  using enum contract::metric::MemoryKind;
  for (const contract::metric::MemoryKind kind :
       {kPoints, kIndices, kPrimvars, kMaterials, kCameras, kTextures}) {
    EXPECT_EQ(device.last_commit().held_by_kind.at(kind),
              committed.held_by_kind.at(kind))
        << contract::metric::kMemoryKindNames.at(std::to_underlying(kind));
  }
}

}  // namespace
}  // namespace umbra::device::cpu
