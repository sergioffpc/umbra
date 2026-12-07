// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of a GPU device, which the GPU module makes (see
// include/umbra/device/gpu/module.h).
//
// BM_Render times the render of a product on the first usable GPU, over
// the plane and the cloud (see benchmarks/device/render_throughput.h for
// the cases and their figures). The module is loaded from beside the
// executable, as umbra loads it, and the device renders from the GPU's own
// memory, its film copied to the host by Render itself, so the time is
// what umbra's render phase spends on that GPU. Its first render compiles
// the OptiX pipeline, or loads it from the driver's cache, which the
// cases' warm-up of 1 s takes out of the times. Without a usable GPU every
// case is skipped, with the reason; any other failure fails it.
//
// The build, rebuild and refit cases of benchmarks/device/commit_cases.h
// run on the first usable GPU as BM_GpuBuild, BM_GpuRebuild and
// BM_GpuRefit: OptiX's geometry acceleration structures (GAS), the bottom
// levels, and its instance acceleration structure (IAS), the top level,
// built in the GPU's memory. A commit's time includes the upload of what
// changed and the waits for the GPU, so it is what a render waits for.
// Without a usable GPU they are skipped too. Every case here needs a GPU,
// so none runs in CI.

#include <benchmark/benchmark.h>

#include <expected>
#include <memory>
#include <string>

#include "device/commit_cases.h"
#include "device/render_throughput.h"
#include "umbra/core/error.h"
#include "umbra/device/device.h"
#include "umbra/device/gpu/module.h"
#include "umbra/device/gpu/module_abi.h"

namespace umbra::device::gpu {
namespace {

// The GPU module, or why it could not be loaded: loaded at its first use
// and never unloaded, since the devices it made are never destroyed.
const std::expected<Module, core::Error>& LoadedModule() {
  static const auto* const module = new std::expected<Module, core::Error>(
      [] -> std::expected<Module, core::Error> {
        auto path = DefaultModulePath();
        if (!path.has_value()) {
          return std::unexpected(path.error());
        }
        return Module::Load(*path);
      }());
  return *module;
}

// A device of the first usable GPU, or why there is none.
using MadeDevice = std::expected<std::unique_ptr<Device>, core::Error>;

// A new device of the first usable GPU, holding nothing.
MadeDevice MakeDevice() {
  const std::expected<Module, core::Error>& module = LoadedModule();
  if (!module.has_value()) {
    return std::unexpected(module.error());
  }
  const std::expected<GpuDevices, core::Error> gpus = module->DescribeDevices();
  if (!gpus.has_value()) {
    return std::unexpected(gpus.error());
  }
  for (const GpuDevice& gpu : gpus->gpus) {
    if (gpu.usability == GpuUsability::kUsable) {
      return module->CreateDevice(gpu.ordinal);
    }
  }
  return std::unexpected(
      core::Error(core::ErrorCode::kUnavailable, "no usable GPU"));
}

// A new device of the first usable GPU holding `scene`.
MadeDevice MakeCommitted(RenderedScene scene) {
  MadeDevice device = MakeDevice();
  if (!device.has_value()) {
    return device;
  }
  if (auto committed = CommitScene(**device, scene); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return device;
}

// The device of the first usable GPU holding `scene`, made and committed
// at its first use and kept for every later case, so that the commit is
// never timed. Never destroyed: a device torn down after main returns
// would outlive the CUDA runtime's own teardown.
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
    // Skipped, not failed, when no GPU can be used: such a machine has
    // nothing to time. Any other failure fails the case.
    if (device.error().code() == core::ErrorCode::kUnavailable) {
      state.SkipWithMessage(std::string(device.error().message()));
    } else {
      state.SkipWithError(std::string(device.error().message()));
    }
    return;
  }
  RenderThroughput(state, **device);
}
BENCHMARK_CAPTURE(BM_Render, plane, RenderedScene::kPlane)
    ->Apply(RenderThroughputCases);
BENCHMARK_CAPTURE(BM_Render, cloud, RenderedScene::kCloud)
    ->Apply(RenderThroughputCases);

[[maybe_unused]] const bool kCommitCasesRegistered =
    RegisterCommitCases("BM_Gpu", MakeDevice);

}  // namespace
}  // namespace umbra::device::gpu
