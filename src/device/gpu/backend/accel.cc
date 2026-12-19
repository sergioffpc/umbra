// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU builds an OptiX acceleration structure. See accel.h for what
// the structures are, and include/umbra/device/memory/accel_update.h for when
// one is built, refitted or rebuilt.
//
// 1. Ask OptiX how much memory the build needs. It needs the output, and
//    a temporary buffer. An update needs a smaller temporary buffer.
// 2. Allocate the temporary buffer and, for a build anew, the output.
// 3. Queue the build on the device's stream, and wait for it. The
//    temporary buffer and the build's inputs can then be freed.
// 4. Keep the handle OptiX returns, and the output it points into.
// 5. Count the build or update into the GPU's tally. Count its time too,
//    on the host's clock, from the sizing to the end of the wait.

#include "accel.h"

#include <optix_types.h>

#include <chrono>
#include <cstdint>
#include <expected>
#include <span>
#include <utility>

#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/bridge/cuda/runtime.h"
#include "umbra/base/bridge/optix/host.h"

namespace umbra::device::gpu::backend {

using base::bridge::cuda::DeviceBuffer;

namespace {

// Runs a build or an update of `inputs` into `output`, with the scratch
// memory `temp`, and waits for it. Returns the handle once the GPU has
// finished. The caller frees `temp` as soon as Run returns.
Result<OptixTraversableHandle> Run(const Gpu& gpu,
                                   const OptixAccelBuildOptions& options,
                                   std::span<const OptixBuildInput> inputs,
                                   const DeviceBuffer& temp,
                                   const DeviceBuffer& output) {
  auto handle = base::bridge::optix::AccelBuild(
      gpu.context, gpu.stream,
      {
          .options = options,
          .inputs = inputs,
          .temp = {.address = temp.address(), .size = temp.size()},
          .output = {.address = output.address(), .size = output.size()},
      },
      "cannot build an acceleration structure");
  if (!handle.has_value()) {
    return handle;
  }
  if (auto done = base::bridge::cuda::Synchronize(
          gpu.stream, "an acceleration structure build failed");
      !done.has_value()) {
    return std::unexpected(done.error());
  }
  return handle;
}

// Builds `accel` as BuildAccel does, without counting it.
Result<void> BuildUncounted(const Gpu& gpu,
                            const OptixAccelBuildOptions& options,
                            std::span<const OptixBuildInput> inputs,
                            AccelStructure& accel) {
  const auto sizes = base::bridge::optix::AccelMemoryUsage(
      gpu.context, options, inputs, "cannot size an acceleration structure");
  if (!sizes.has_value()) {
    return std::unexpected(sizes.error());
  }
  // An update refits the boxes of the structure in place, in the memory it
  // was built into, and needs only the update's smaller scratch memory.
  const bool updates = options.operation == OPTIX_BUILD_OPERATION_UPDATE;
  auto temp = DeviceBuffer::Allocate(updates ? sizes->tempUpdateSizeInBytes
                                             : sizes->tempSizeInBytes);
  if (!temp.has_value()) {
    return std::unexpected(temp.error());
  }
  if (updates) {
    return Run(gpu, options, inputs, *temp, accel.memory)
        .transform(
            [&](OptixTraversableHandle handle) { accel.handle = handle; });
  }
  // A build anew goes into memory of its own, which replaces the old one
  // only once the build succeeds.
  auto output = DeviceBuffer::Allocate(sizes->outputSizeInBytes);
  if (!output.has_value()) {
    return std::unexpected(output.error());
  }
  return Run(gpu, options, inputs, *temp, *output)
      .transform([&](OptixTraversableHandle handle) {
        accel = {.memory = std::move(*output), .handle = handle};
      });
}

}  // namespace

Result<void> BuildAccel(const Gpu& gpu, const OptixAccelBuildOptions& options,
                        std::span<const OptixBuildInput> inputs,
                        AccelStructure& accel) {
  const auto start = std::chrono::steady_clock::now();
  Result<void> built = BuildUncounted(gpu, options, inputs, accel);
  if (built.has_value() && gpu.tally != nullptr) {
    BuildTally& tally = *gpu.tally;
    if (options.operation == OPTIX_BUILD_OPERATION_UPDATE) {
      ++tally.refits;
    } else {
      ++tally.builds;
    }
    tally.time += std::chrono::steady_clock::now() - start;
  }
  return built;
}

OptixAccelBuildOptions BuildOptions(unsigned flags,
                                    OptixBuildOperation operation,
                                    std::uint32_t keys) {
  return {
      .buildFlags = flags,
      .operation = operation,
      .motionOptions = MotionOptions(keys),
  };
}

OptixMotionOptions MotionOptions(std::uint32_t keys) {
  // A single key is no motion: OptiX takes one key, and ignores the times.
  if (keys < 2) {
    return {
        .numKeys = 1,
        .flags = OPTIX_MOTION_FLAG_NONE,
        .timeBegin = 0.0F,
        .timeEnd = 0.0F,
    };
  }
  return {
      .numKeys = static_cast<std::uint16_t>(keys),
      .flags = OPTIX_MOTION_FLAG_NONE,
      .timeBegin = kMotionBegin,
      .timeEnd = kMotionEnd,
  };
}

}  // namespace umbra::device::gpu::backend
