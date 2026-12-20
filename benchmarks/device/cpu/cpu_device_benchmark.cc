// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of a CPU device (see include/umbra/device/cpu/cpu_device.h).
//
// BM_CommitPlane measures what a commit costs beyond its geometry. It times
// the first commit of the plane fixture on a device that holds nothing. The
// fixture is two triangles, a light and a camera. The commit copies the change
// set into the device's memory and builds the scene's structures. Every
// render pays this cost at its first commit, whatever the scene. So it is the
// floor under the commit time of any scene.
//
// BM_Render measures the render throughput of the device of NUMA node 0. That
// device renders with every core of its node, over the plane and the cloud.
// benchmarks/device/pipeline/render_throughput.h describes the cases and their
// figures. On a machine of one NUMA node, the device is the whole CPU, as
// umbra renders with it. On a machine of several nodes, umbra renders with a
// device per node, each from its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md). The CPU's
// throughput is then about this device's times the nodes.
//
// BM_RenderTiles measures how the side of a tile changes the render
// throughput. It runs BM_Render's cases, in the full suite only, over tiles
// of 8, 16, 32 and 64 pixels a side. A batch is cut into these tiles. The
// frames are 1080p and 4K. These cases set kTileSize
// (include/umbra/device/cpu/cpu_device.h,
// docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
// The plane's rays cost little. So the plane shows what handing tiles out and
// writing the film cost. The cloud's rays miss the caches. So the cloud shows
// what tracing neighboring rays together gains. Each side renders on a device
// of its own, which holds its own copy of the scene.
//
// The cases of benchmarks/device/pipeline/commit_cases.h run on a CPU device of
// NUMA node 0. They are BM_CpuBuild, BM_CpuRebuild, BM_CpuRefit and BM_CpuCopy.
// The structures are Embree's BVHs. The device builds the BLASes in parallel
// over its arena.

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

// Makes a new device of node 0 that holds `scene`, with tiles of side
// `tile_size`.
MadeDevice MakeCommitted(pipeline::RenderedScene scene,
                         std::int32_t tile_size) {
  if (auto initialized = base::bridge::embree::Initialize();
      !initialized.has_value()) {
    return std::unexpected(initialized.error());
  }
  auto device = std::make_unique<CpuDevice>(
      base::identity::NumaNode{0},
      base::math::Vector2i<base::math::Raster>(tile_size, tile_size));
  if (auto committed = pipeline::CommitScene(*device, scene);
      !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return device;
}

// The device of node 0 that holds `scene`, with tiles of side `tile_size`.
// The device is made and committed at its first use, and kept for every later
// case. So no case times the commit, and a case renders from memory that its
// warm-up has touched. The device is never destroyed. A device torn down after
// main returns would outlive the teardown of oneTBB and Embree.
const MadeDevice& CommittedDevice(pipeline::RenderedScene scene,
                                  std::int32_t tile_size) {
  static auto* const devices =
      new std::map<std::pair<pipeline::RenderedScene, std::int32_t>,
                   MadeDevice>();
  const std::pair key(scene, tile_size);
  const auto found = devices->find(key);
  return found != devices->end()
             ? found->second
             : devices->emplace(key, MakeCommitted(scene, tile_size))
                   .first->second;
}

// Times the render throughput case `state` names on the device that holds
// `scene`, with tiles of side `tile_size`.
void RenderOnTiles(benchmark::State& state, pipeline::RenderedScene scene,
                   std::int32_t tile_size) {
  const MadeDevice& device = CommittedDevice(scene, tile_size);
  if (!device.has_value()) {
    state.SkipWithError(std::string(device.error().message()));
    return;
  }
  pipeline::RenderThroughput(state, **device);
}

// Measures the render throughput of the device of node 0, with tiles of
// kTileSize, over `scene`.
void BM_Render(benchmark::State& state, pipeline::RenderedScene scene) {
  RenderOnTiles(state, scene, kTileSize.x());
}
BENCHMARK_CAPTURE(BM_Render, plane, pipeline::RenderedScene::kPlane)
    ->Apply(pipeline::RenderThroughputCases);
BENCHMARK_CAPTURE(BM_Render, cloud, pipeline::RenderedScene::kCloud)
    ->Apply(pipeline::RenderThroughputCases);

// Registers BM_RenderTiles/`name`, which renders `scene` over each side of
// tile. The arguments are RenderThroughput's, then the side.
void RegisterTileCases(std::string_view name, pipeline::RenderedScene scene) {
  benchmark::RegisterBenchmark(
      "BM_RenderTiles/" + std::string(name),
      [scene](benchmark::State& state) {
        constexpr int kTile = 3;
        RenderOnTiles(state, scene,
                      static_cast<std::int32_t>(state.range(kTile)));
      })
      ->ArgNames({"window", "passes", "vars", "tile"})
      ->ArgsProduct({{1080, 2160}, {16}, {1, 4}, {8, 16, 32, 64}})
      ->UseManualTime()
      ->Unit(benchmark::kMillisecond)
      ->Apply(bench::Micro);
}

[[maybe_unused]] const bool kTileCasesRegistered = [] {
  if (bench::FullSuite()) {
    RegisterTileCases("plane", pipeline::RenderedScene::kPlane);
    RegisterTileCases("cloud", pipeline::RenderedScene::kCloud);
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
