// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of a CPU device, the part of umbra that renders with the cores of
// one NUMA node (include/umbra/device/cpu/cpu_device.h). They time its two
// jobs. At a commit, the device copies the prims that changed and builds trees
// of boxes over them. In a render, it follows the paths of light.
//
// BM_CommitPlane times the smallest commit there is: the first one, of two
// triangles, a light and a camera, on a device that holds nothing. It shows
// what a commit costs whatever the scene. Every render pays that at its first
// commit, so no scene commits faster.
//
// BM_Render times how many samples per second the device of NUMA node 0
// renders, with all the cores of the node.
// benchmarks/device/pipeline/render_throughput.h describes its scenes, the
// plane and the cloud, and its figures. On a machine of one NUMA node, that
// device is the whole CPU. On a machine of several, umbra renders with one
// device per node, each from its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md). The rate of the
// whole CPU is then about that of this device, times the number of nodes.
//
// BM_RenderImageTiles times the same renders over image tiles of 8, 16, 32 and
// 64 pixels a side, in frames of 1080p and 4K. An image tile is the square of
// pixels that one thread renders before it takes another
// (src/device/cpu/render.h). kImageTileSize is chosen from these cases
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md). They
// run in the full suite only. The two scenes show the two sides of the choice:
//
// - The rays of the plane cost little, so the plane shows what it costs to hand
//   out the image tiles and to write the film.
// - The rays of the cloud often read what the caches do not hold, so the cloud
//   shows what is gained by tracing neighboring rays together.
//
// Each size renders on a device of its own, with its own copy of the scene.
//
// BM_CpuBuild, BM_CpuRebuild, BM_CpuRefit and BM_CpuCopy time the parts of a
// commit, on a CPU device of NUMA node 0.
// benchmarks/device/pipeline/commit_cases.h describes them, and a GPU device
// runs them too. Here the trees are Embree's BVHs, and the device builds those
// of the prototypes in parallel, on the threads of its arena.

#include <benchmark/benchmark.h>

#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "device/pipeline/commit_cases.h"
#include "device/pipeline/render_throughput.h"
#include "fixtures/scenes.h"
#include "micro.h"
#include "umbra/base/bridge/embree/embree.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/pipeline/device.h"

namespace umbra::device::cpu {
namespace {

// Measures the floor of a commit's cost: the first commit of the plane
// fixture, on a fresh device each iteration.
void BM_CommitPlane(benchmark::State& state) {
  if (!base::bridge::embree::Initialize().has_value()) {
    state.SkipWithError("Embree cannot be initialized");
    return;
  }
  const fixtures::Scene scene = fixtures::Plane();
  std::optional<CpuDevice> device;
  for (auto _ : state) {
    // Each commit needs a fresh device, made and destroyed outside the timed
    // region. A second commit of the same additions would fail, since the
    // device already holds their ids.
    state.PauseTiming();
    device.emplace(base::identity::NumaNode{0});
    state.ResumeTiming();
    const std::expected<void, base::core::Error> committed =
        device->Commit(scene.changes());
    state.PauseTiming();
    device.reset();
    state.ResumeTiming();
    if (!committed.has_value()) {
      state.SkipWithError("the commit failed");
      return;
    }
  }
  state.counters["triangles"] =
      benchmark::Counter(static_cast<double>(scene.triangles()));
}
BENCHMARK(BM_CommitPlane)->Apply(bench::Micro);

// A device of node 0, or the error that says why it could not be made.
using MadeDevice = std::expected<std::unique_ptr<CpuDevice>, base::core::Error>;

// Makes a new device of node 0 that holds `scene`, with image tiles of side
// `image_tile_size`.
MadeDevice MakeCommitted(pipeline::RenderedScene scene,
                         std::int32_t image_tile_size) {
  if (auto initialized = base::bridge::embree::Initialize();
      !initialized.has_value()) {
    return std::unexpected(initialized.error());
  }
  auto device = std::make_unique<CpuDevice>(
      base::identity::NumaNode{0}, base::math::Vector2i<base::math::Raster>(
                                       image_tile_size, image_tile_size));
  if (auto committed = pipeline::CommitScene(*device, scene);
      !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return device;
}

// The device of node 0 that holds `scene`, with image tiles of side
// `image_tile_size`. The device is made and committed at its first use, and
// kept for every later case. So no case times the commit, and a case renders
// from memory that its warm-up has touched. The device is never destroyed. A
// device torn down after main returns would outlive the teardown of oneTBB and
// Embree.
const MadeDevice& CommittedDevice(pipeline::RenderedScene scene,
                                  std::int32_t image_tile_size) {
  static auto* const devices =
      new std::map<std::pair<pipeline::RenderedScene, std::int32_t>,
                   MadeDevice>();
  const std::pair key(scene, image_tile_size);
  const auto found = devices->find(key);
  return found != devices->end()
             ? found->second
             : devices->emplace(key, MakeCommitted(scene, image_tile_size))
                   .first->second;
}

// Times the render throughput case `state` names on the device that holds
// `scene`, with image tiles of side `image_tile_size`.
void RenderOnImageTiles(benchmark::State& state, pipeline::RenderedScene scene,
                        std::int32_t image_tile_size) {
  const MadeDevice& device = CommittedDevice(scene, image_tile_size);
  if (!device.has_value()) {
    state.SkipWithError(std::string(device.error().message()));
    return;
  }
  pipeline::RenderThroughput(state, **device);
}

// Measures the render throughput of the device of node 0, with image tiles of
// kImageTileSize, over `scene`.
void BM_Render(benchmark::State& state, pipeline::RenderedScene scene) {
  RenderOnImageTiles(state, scene, kImageTileSize.x());
}
BENCHMARK_CAPTURE(BM_Render, plane, pipeline::RenderedScene::kPlane)
    ->Apply(pipeline::RenderThroughputCases);
BENCHMARK_CAPTURE(BM_Render, cloud, pipeline::RenderedScene::kCloud)
    ->Apply(pipeline::RenderThroughputCases);

// Registers BM_RenderImageTiles/`name`, which renders `scene` over each side of
// image tile. The arguments are RenderThroughput's, then the side.
void RegisterImageTileCases(std::string_view name,
                            pipeline::RenderedScene scene) {
  benchmark::RegisterBenchmark(
      "BM_RenderImageTiles/" + std::string(name),
      [scene](benchmark::State& state) {
        constexpr int kImageTile = 3;
        RenderOnImageTiles(state, scene,
                           static_cast<std::int32_t>(state.range(kImageTile)));
      })
      ->ArgNames({"window", "passes", "vars", "image_tile"})
      ->ArgsProduct({{1080, 2160}, {16}, {1, 4}, {8, 16, 32, 64}})
      ->UseManualTime()
      ->Unit(benchmark::kMillisecond)
      ->Apply(bench::Micro);
}

[[maybe_unused]] const bool kImageTileCasesRegistered = [] {
  if (bench::FullSuite()) {
    RegisterImageTileCases("plane", pipeline::RenderedScene::kPlane);
    RegisterImageTileCases("cloud", pipeline::RenderedScene::kCloud);
  }
  return true;
}();

// Makes a CPU device of node 0, once Embree is initialized.
std::expected<std::unique_ptr<pipeline::Device>, base::core::Error>
MakeCpuDevice() {
  if (const auto initialized = base::bridge::embree::Initialize();
      !initialized.has_value()) {
    return std::unexpected(initialized.error());
  }
  return std::make_unique<CpuDevice>(base::identity::NumaNode{0});
}

[[maybe_unused]] const bool kCommitCasesRegistered =
    pipeline::RegisterCommitCases("BM_Cpu", MakeCpuDevice);

}  // namespace
}  // namespace umbra::device::cpu
