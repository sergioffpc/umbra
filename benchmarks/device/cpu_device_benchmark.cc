// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of a CPU device (see include/umbra/device/cpu/cpu_device.h).
//
// BM_CommitPlane times the first commit of the plane fixture, two triangles
// and a camera, on a device that holds nothing: what a commit costs beyond
// its geometry, the copy of the change set into the device's memory and
// the build of one bottom-level and one top-level BVH. Every render pays it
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
// The build, rebuild and refit cases of benchmarks/device/commit_cases.h
// run on a CPU device of NUMA node 0, as BM_CpuBuild, BM_CpuRebuild and
// BM_CpuRefit: Embree's BVHs, the bottom levels built in parallel over the
// device's arena.

#include <benchmark/benchmark.h>

#include <expected>
#include <memory>
#include <optional>
#include <string>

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

// A new device of node 0 holding `scene`.
MadeDevice MakeCommitted(RenderedScene scene) {
  if (auto initialized = ext::embree::Initialize(); !initialized.has_value()) {
    return std::unexpected(initialized.error());
  }
  auto device = std::make_unique<CpuDevice>(0);
  if (auto committed = CommitScene(*device, scene); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return device;
}

// The device of node 0 holding `scene`, made and committed at its first
// use and kept for every later case, so that the commit is never timed and
// a case renders from a device whose memory its warm-up has touched. Never
// destroyed: a device torn down after main returns would outlive oneTBB's
// and Embree's own teardown.
const MadeDevice& CommittedDevice(RenderedScene scene) {
  if (scene == RenderedScene::kPlane) {
    static const auto* const plane =
        new MadeDevice(MakeCommitted(RenderedScene::kPlane));
    return *plane;
  }
  static const auto* const cloud =
      new MadeDevice(MakeCommitted(RenderedScene::kCloud));
  return *cloud;
}

void BM_Render(benchmark::State& state, RenderedScene scene) {
  const MadeDevice& device = CommittedDevice(scene);
  if (!device.has_value()) {
    state.SkipWithError(std::string(device.error().message()));
    return;
  }
  RenderThroughput(state, **device);
}
BENCHMARK_CAPTURE(BM_Render, plane, RenderedScene::kPlane)
    ->Apply(RenderThroughputCases);
BENCHMARK_CAPTURE(BM_Render, cloud, RenderedScene::kCloud)
    ->Apply(RenderThroughputCases);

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
