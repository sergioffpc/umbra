// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of a GPU device, which the GPU module makes
// (include/umbra/device/gpu/module.h). They time what a GPU spends on the two
// phases of a frame, the render and the commit. Every case here needs a GPU, so
// none runs in CI.
//
// The render. BM_Render measures how many samples per second the first usable
// GPU renders, over two scenes, the plane and the cloud.
// benchmarks/device/pipeline/render_throughput.h describes the cases and their
// figures. The module loads from beside the executable, as umbra loads it. The
// device renders from the GPU's own memory, and Render itself copies the film
// to the host. So the time is what umbra's render phase spends on that GPU.
//
// What is kept out. The device's first render compiles the OptiX pipeline, or
// loads it from the driver's cache. The cases' warm-up of 1 s keeps that out of
// the times. Without a usable GPU, every case is skipped, with the reason. Any
// other failure fails the case.
//
// The commit. The cases of benchmarks/device/pipeline/commit_cases.h run on the
// first usable GPU as BM_GpuBuild, BM_GpuRebuild, BM_GpuRefit and BM_GpuCopy.
// They time the trees of boxes that let a ray skip most of a scene
// (include/umbra/device/memory/accel_update.h). The BLASes, one per piece of
// geometry, are OptiX's geometry acceleration structures (GAS). The TLAS, over
// all the instances, is its instance acceleration structure (IAS). The device
// builds them in the GPU's memory. A commit's time includes the upload of what
// changed and the waits for the GPU. So it is what a render waits for. Without
// a usable GPU, these cases are skipped too.

#include <benchmark/benchmark.h>

#include <expected>
#include <memory>
#include <string>

#include "device/pipeline/commit_cases.h"
#include "device/pipeline/render_throughput.h"
#include "umbra/base/core/error.h"
#include "umbra/device/gpu/module.h"
#include "umbra/device/gpu/module_abi.h"
#include "umbra/device/pipeline/device.h"

namespace umbra::device::gpu {
namespace {

// The GPU module, or the error that says why it could not be loaded. The
// module loads at its first use. It is never unloaded, since the devices it
// made are never destroyed.
const std::expected<Module, base::core::Error>& LoadedModule() {
  static const auto* const module =
      new std::expected<Module, base::core::Error>(
          [] -> std::expected<Module, base::core::Error> {
            auto path = DefaultModulePath();
            if (!path.has_value()) {
              return std::unexpected(path.error());
            }
            return Module::Load(*path);
          }());
  return *module;
}

// A device of the first usable GPU, or the error that says why there is none.
using MadeDevice =
    std::expected<std::unique_ptr<pipeline::Device>, base::core::Error>;

// Makes a new device of the first usable GPU, which holds nothing.
MadeDevice MakeDevice() {
  const std::expected<Module, base::core::Error>& module = LoadedModule();
  if (!module.has_value()) {
    return std::unexpected(module.error());
  }
  const std::expected<GpuDevices, base::core::Error> gpus =
      module->DescribeDevices();
  if (!gpus.has_value()) {
    return std::unexpected(gpus.error());
  }
  for (const GpuDevice& gpu : gpus->gpus) {
    if (gpu.usability == GpuUsability::kUsable) {
      return module->CreateDevice(gpu.ordinal);
    }
  }
  return std::unexpected(
      base::core::Error(base::core::ErrorCode::kUnavailable, "no usable GPU"));
}

// Makes a new device of the first usable GPU, which holds `scene`.
MadeDevice MakeCommitted(pipeline::RenderedScene scene) {
  MadeDevice device = MakeDevice();
  if (!device.has_value()) {
    return device;
  }
  if (auto committed = pipeline::CommitScene(**device, scene);
      !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return device;
}

// The device of the first usable GPU that holds `scene`. The device is made
// and committed at its first use, and kept for every later case. So no case
// times the commit. The device is never destroyed. A device torn down after
// main returns would outlive the CUDA runtime's own teardown.
const MadeDevice& CommittedDevice(pipeline::RenderedScene scene) {
  if (scene == pipeline::RenderedScene::kPlane) {
    static const auto* const plane =
        new MadeDevice(MakeCommitted(pipeline::RenderedScene::kPlane));
    return *plane;
  }
  static const auto* const cloud =
      new MadeDevice(MakeCommitted(pipeline::RenderedScene::kCloud));
  return *cloud;
}

// Ends `state` for want of `device`. A machine without a usable GPU has
// nothing to time, so the case is skipped. Any other failure fails the case.
void SkipFor(benchmark::State& state, const MadeDevice& device) {
  if (device.error().code() == base::core::ErrorCode::kUnavailable) {
    state.SkipWithMessage(std::string(device.error().message()));
  } else {
    state.SkipWithError(std::string(device.error().message()));
  }
}

// Measures the render throughput of the first usable GPU over `scene`.
void BM_Render(benchmark::State& state, pipeline::RenderedScene scene) {
  const MadeDevice& device = CommittedDevice(scene);
  if (!device.has_value()) {
    SkipFor(state, device);
    return;
  }
  pipeline::RenderThroughput(state, **device);
}
BENCHMARK_CAPTURE(BM_Render, plane, pipeline::RenderedScene::kPlane)
    ->Apply(pipeline::RenderThroughputCases);
BENCHMARK_CAPTURE(BM_Render, cloud, pipeline::RenderedScene::kCloud)
    ->Apply(pipeline::RenderThroughputCases);

[[maybe_unused]] const bool kCommitCasesRegistered =
    pipeline::RegisterCommitCases("BM_Gpu", MakeDevice);

}  // namespace
}  // namespace umbra::device::gpu
