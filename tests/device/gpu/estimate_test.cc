// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a GPU device estimates a frame's memory without a commit
// (src/device/gpu/backend/estimate.cc), through the GPU module of the build
// tree. They need a GPU, and skip without one. They check that:
//
// - what the device holds once it has committed the frame and rendered its
//   product lies within the estimate, kind by kind, and equals it in every
//   kind but the lights, whose sums of powers are a range;
// - the estimate leaves what the device holds as it was.
//
// The scene is that of tests/device/pipeline/estimated_scene.h.

#include <gtest/gtest.h>

#include <array>
#include <memory>
#include <utility>

#include "../pipeline/estimated_scene.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/device/gpu/module.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/device/pipeline/memory_estimate.h"

namespace umbra::device::gpu {
namespace {

using ::umbra::device::pipeline::testing::EstimatedScene;

// The device on the first GPU that `module` describes. None when the GPU is
// not usable, or the device cannot be made.
std::unique_ptr<pipeline::Device> UsableGpu(const Module& module) {
  const auto gpus = module.DescribeDevices();
  if (!gpus.has_value() || gpus->gpus.empty() ||
      gpus->gpus.front().usability != GpuUsability::kUsable) {
    return nullptr;
  }
  auto created = module.CreateDevice(gpus->gpus.front().ordinal);
  return created.has_value() ? *std::move(created) : nullptr;
}

// Renders the product of `scene` on `device`, which holds the scene.
void RenderOn(pipeline::Device& device, EstimatedScene& scene) {
  contract::pass::ImageTileCounter passes(scene.frame().samples_per_pixel);
  contract::film::HostFilm film;
  contract::pass::BatchLog unrecorded;
  const auto rendered = device.Render(scene.frame(), passes, film, unrecorded);
  ASSERT_TRUE(rendered.has_value()) << rendered.error().message();
}

// The device estimates the frame, then commits it and renders its product. A
// commit of no change then counts all that it holds, the film and the paths
// with the rest. Each kind lies within the estimate, and every kind but the
// lights is known to the byte.
TEST(GpuEstimateTest, HoldsWithinTheEstimateOnceCommittedAndRendered) {
  auto module = Module::Load(UMBRA_GPU_MODULE_PATH);
  ASSERT_TRUE(module.has_value()) << module.error().message();
  const std::unique_ptr<pipeline::Device> gpu = UsableGpu(*module);
  if (gpu == nullptr) {
    GTEST_SKIP() << "no usable GPU";
  }
  EstimatedScene scene;
  const std::array products = {scene.frame()};

  const auto estimate = gpu->EstimateMemory(scene.changes(), products);

  ASSERT_TRUE(estimate.has_value()) << estimate.error().message();
  ASSERT_TRUE(gpu->Commit(scene.changes()).has_value());
  RenderOn(*gpu, scene);
  ASSERT_TRUE(gpu->Commit(scene.unchanged()).has_value());
  const contract::metric::HeldByKind& held = gpu->last_commit().held_by_kind;
  pipeline::testing::ExpectHeldWithin(*estimate, held);
  using enum contract::metric::MemoryKind;
  const contract::metric::RangeByKind kinds = estimate->ByKind();
  for (std::size_t index = 0; index < contract::metric::kMemoryKinds; ++index) {
    const auto kind = static_cast<contract::metric::MemoryKind>(index);
    if (kind != kLights) {
      EXPECT_EQ(kinds.at(kind),
                contract::metric::ByteRange::Exactly(held.at(kind)))
          << contract::metric::kMemoryKindNames.at(index);
    }
  }
  EXPECT_GT(kinds.at(kStructures).minimum, base::quantity::Bytes());
  EXPECT_GT(kinds.at(kFilms).minimum, base::quantity::Bytes());
  EXPECT_GT(kinds.at(kPaths).minimum, base::quantity::Bytes());
  EXPECT_TRUE(estimate->capacity.has_value());
}

// An estimate before the first commit leaves the device holding nothing. One
// after a commit leaves its figures as they were, and the next commit of no
// change counts the same bytes.
TEST(GpuEstimateTest, LeavesWhatTheDeviceHoldsAsItWas) {
  auto module = Module::Load(UMBRA_GPU_MODULE_PATH);
  ASSERT_TRUE(module.has_value()) << module.error().message();
  const std::unique_ptr<pipeline::Device> gpu = UsableGpu(*module);
  if (gpu == nullptr) {
    GTEST_SKIP() << "no usable GPU";
  }
  const EstimatedScene scene;

  ASSERT_TRUE(gpu->EstimateMemory(scene.changes(), {}).has_value());
  const contract::metric::CommitFigures before = gpu->last_commit();
  ASSERT_TRUE(gpu->Commit(scene.changes()).has_value());
  const contract::metric::CommitFigures committed = gpu->last_commit();
  ASSERT_TRUE(gpu->EstimateMemory(scene.changes(), {}).has_value());
  const contract::metric::CommitFigures estimated = gpu->last_commit();
  ASSERT_TRUE(gpu->Commit(scene.unchanged()).has_value());

  EXPECT_EQ(before.held_bytes, base::quantity::Bytes());
  EXPECT_EQ(estimated.held_bytes, committed.held_bytes);
  EXPECT_EQ(estimated.held_by_kind.bytes, committed.held_by_kind.bytes);
  EXPECT_EQ(gpu->last_commit().held_by_kind.bytes,
            committed.held_by_kind.bytes);
}

}  // namespace
}  // namespace umbra::device::gpu
