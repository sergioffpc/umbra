// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of a CPU device (see include/umbra/device/cpu/cpu_device.h).
//
// BM_CommitPlane times the first commit of the plane fixture, two triangles
// and a camera, on a device that holds nothing: what a commit costs beyond
// its geometry, the copy of the change set into the device's memory and
// the build of one BLAS and one TLAS. Every render pays it
// at its first commit whatever the scene, so it is the floor under the
// commit time of any scene.
//
// BM_Render times the render of a product on the device of NUMA node 0,
// which renders with every core of its node, over the plane and the cloud
// (see benchmarks/device/render_throughput.h for the cases and their
// figures). On a machine of one NUMA node that is the whole CPU, as umbra
// renders with it; on one of several, umbra renders with a device per
// node, each from its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md), so the CPU's
// throughput is about this device's times the nodes.
//
// BM_RenderTiles, in the full suite only, is BM_Render over the sides of the
// tiles a batch is cut into, 8, 16, 32 and 64 pixels, of a 1080p and of a 4K
// frame: what kTileSize (include/umbra/device/cpu/cpu_device.h) is set from
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
// The plane, whose rays cost little, shows what handing tiles out and
// writing the film cost; the cloud, whose rays miss the caches, what tracing
// neighboring rays together gains. Each side renders on a device of its own,
// which holds its own copy of the scene.
//
// The build, rebuild and refit cases of benchmarks/device/commit_cases.h
// run on a CPU device of NUMA node 0, as BM_CpuBuild, BM_CpuRebuild and
// BM_CpuRefit: Embree's BVHs, the BLASes built in parallel over the
// device's arena.

#include <benchmark/benchmark.h>

#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "device/commit_cases.h"
#include "device/render_throughput.h"
#include "fixtures/scenes.h"
#include "micro.h"
#include "umbra/core/error.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/device.h"
#include "umbra/ext/embree/embree.h"

namespace umbra::device::cpu {
namespace {

void BM_CommitPlane(benchmark::State& state) {
  if (!ext::embree::Initialize().has_value()) {
    state.SkipWithError("Embree cannot be initialized");
    return;
  }
  const fixtures::Scene scene = fixtures::Plane();
  std::optional<CpuDevice> device;
  for (auto _ : state) {
    // A fresh device for each commit, made and destroyed outside the timed
    // region: a second commit of the same additions would fail, since the
    // device already holds their ids.
    state.PauseTiming();
    device.emplace(0);
    state.ResumeTiming();
    const std::expected<void, core::Error> committed =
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

// A device of node 0, or why it could not be made.
using MadeDevice = std::expected<std::unique_ptr<CpuDevice>, core::Error>;

// A new device of node 0 holding `scene`, with tiles of side `tile_size`.
MadeDevice MakeCommitted(RenderedScene scene, std::int32_t tile_size) {
  if (auto initialized = ext::embree::Initialize(); !initialized.has_value()) {
    return std::unexpected(initialized.error());
  }
  auto device = std::make_unique<CpuDevice>(0, tile_size);
  if (auto committed = CommitScene(*device, scene); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return device;
}

// The device of node 0 holding `scene`, with tiles of side `tile_size`, made
// and committed at its first use and kept for every later case, so that the
// commit is never timed and a case renders from a device whose memory its
// warm-up has touched. Never destroyed: a device torn down after main returns
// would outlive oneTBB's and Embree's own teardown.
const MadeDevice& CommittedDevice(RenderedScene scene, std::int32_t tile_size) {
  static auto* const devices =
      new std::map<std::pair<RenderedScene, std::int32_t>, MadeDevice>();
  const std::pair key(scene, tile_size);
  const auto found = devices->find(key);
  return found != devices->end()
             ? found->second
             : devices->emplace(key, MakeCommitted(scene, tile_size))
                   .first->second;
}

// Times the render throughput case `state` names on the device of `scene`
// and `tile_size`.
void RenderOnTiles(benchmark::State& state, RenderedScene scene,
                   std::int32_t tile_size) {
  const MadeDevice& device = CommittedDevice(scene, tile_size);
  if (!device.has_value()) {
    state.SkipWithError(std::string(device.error().message()));
    return;
  }
  RenderThroughput(state, **device);
}

void BM_Render(benchmark::State& state, RenderedScene scene) {
  RenderOnTiles(state, scene, kTileSize);
}
BENCHMARK_CAPTURE(BM_Render, plane, RenderedScene::kPlane)
    ->Apply(RenderThroughputCases);
BENCHMARK_CAPTURE(BM_Render, cloud, RenderedScene::kCloud)
    ->Apply(RenderThroughputCases);

// Registers BM_RenderTiles/`name`, the renders of `scene` over the tiles'
// sides, in the full suite. The arguments are RenderThroughput's, then the
// side.
void RegisterTileCases(std::string_view name, RenderedScene scene) {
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
    RegisterTileCases("plane", RenderedScene::kPlane);
    RegisterTileCases("cloud", RenderedScene::kCloud);
  }
  return true;
}();

// A CPU device of node 0, once Embree is initialized.
std::expected<std::unique_ptr<device::Device>, core::Error> MakeCpuDevice() {
  if (const auto initialized = ext::embree::Initialize();
      !initialized.has_value()) {
    return std::unexpected(initialized.error());
  }
  return std::make_unique<CpuDevice>(0);
}

[[maybe_unused]] const bool kCommitCasesRegistered =
    RegisterCommitCases("BM_Cpu", MakeCpuDevice);

}  // namespace
}  // namespace umbra::device::cpu
