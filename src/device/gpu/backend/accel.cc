// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU builds an OptiX acceleration structure. accel.h says what the
// structures are, and include/umbra/device/memory/accel_update.h when one is
// built, refitted or rebuilt.
//
// OptiX allocates no memory of the GPU by itself. It says how much a build
// needs, and the caller provides it. A build needs two pieces: the output,
// where the structure stays, and a temporary buffer, which it needs only while
// it runs.
//
// 1. Ask OptiX how large both pieces are. An update writes into the output it
//    already has, and needs a smaller temporary buffer.
// 2. Allocate the temporary buffer and, for a build anew, the output.
// 3. Queue the build on the device's stream, and wait for it. The temporary
//    buffer and the build's inputs can then be freed.
// 4. Keep the handle that OptiX returns, and the output that it points into.
// 5. Count the build or update into the GPU's tally, with its time on the
//    host's clock, from step 1 to the end of the wait.

#include "accel.h"

#include <driver_types.h>
#include <optix_types.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <span>
#include <utility>

#include "accounts.h"
#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/bridge/cuda/runtime.h"
#include "umbra/base/bridge/optix/host.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/commit_figures.h"

namespace umbra::device::gpu::backend {

using base::bridge::cuda::DeviceBuffer;

namespace {

// The memory that `buffer` holds, as a build takes it.
base::bridge::optix::DeviceMemory MemoryOf(const DeviceBuffer& buffer) {
  return {.address = buffer.address(), .size = buffer.size()};
}

// Runs the build or the update that `request` describes, and waits for it.
// Returns the handle once the GPU has finished. The caller frees the scratch
// memory as soon as Run returns.
Result<OptixTraversableHandle> Run(
    const Gpu& gpu, const base::bridge::optix::AccelBuildRequest& request) {
  auto handle =
      base::bridge::optix::AccelBuild(gpu.context, gpu.stream, request,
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
                            AccelStructure& accel,
                            std::span<const OptixAccelEmitDesc> emitted) {
  const auto sizes = base::bridge::optix::AccelMemoryUsage(
      gpu.context, options, inputs, "cannot size an acceleration structure");
  if (!sizes.has_value()) {
    return std::unexpected(sizes.error());
  }
  // An update refits the boxes of the structure in place, in the memory it
  // was built into, and needs only the update's smaller scratch memory.
  const bool updates = options.operation == OPTIX_BUILD_OPERATION_UPDATE;
  auto temp = DeviceBuffer::Allocate(
      updates ? sizes->temp_update : sizes->temp,
      AccountOf(contract::metric::MemoryKind::kStructures));
  if (!temp.has_value()) {
    return std::unexpected(temp.error());
  }
  const auto run = [&](const DeviceBuffer& output) {
    return Run(gpu, {
                        .options = options,
                        .inputs = inputs,
                        .temp = MemoryOf(*temp),
                        .output = MemoryOf(output),
                        .emitted = emitted,
                    });
  };
  if (updates) {
    return run(accel.memory).transform([&](OptixTraversableHandle handle) {
      accel.handle = handle;
    });
  }
  // A build anew goes into memory of its own, which replaces the old one
  // only once the build succeeds.
  auto output = DeviceBuffer::Allocate(
      sizes->output, AccountOf(contract::metric::MemoryKind::kStructures));
  if (!output.has_value()) {
    return std::unexpected(output.error());
  }
  return run(*output).transform([&](OptixTraversableHandle handle) {
    accel = {.memory = std::move(*output), .handle = handle};
  });
}

// The box that an IAS build wrote into `box`, an OptixAabb in the GPU's
// memory, brought to the host. It holds every instance over the whole shutter.
// Waits for the copy.
Result<base::math::Boxf<base::math::World>> ReadBox(const DeviceBuffer& box,
                                                    cudaStream_t stream) {
  std::array<OptixAabb, 1> read{};
  return box.Read(std::as_writable_bytes(std::span(read)), {}, stream)
      .and_then([&] {
        return base::bridge::cuda::Synchronize(
            stream, "cannot read the box of the IAS");
      })
      .transform([&] {
        const OptixAabb& aabb = read.front();
        return base::math::Boxf<base::math::World>(
            {aabb.minX, aabb.minY, aabb.minZ},
            {aabb.maxX, aabb.maxY, aabb.maxZ});
      });
}

}  // namespace

Result<void> BuildAccel(const Gpu& gpu, const OptixAccelBuildOptions& options,
                        std::span<const OptixBuildInput> inputs,
                        AccelStructure& accel,
                        std::span<const OptixAccelEmitDesc> emitted) {
  const auto start = std::chrono::steady_clock::now();
  Result<void> built = BuildUncounted(gpu, options, inputs, accel, emitted);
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

Result<base::math::Boxf<base::math::World>> BuildBoxed(
    const Gpu& gpu, const OptixAccelBuildOptions& options,
    std::span<const OptixBuildInput> inputs, AccelStructure& ias) {
  auto box = DeviceBuffer::Allocate(
      base::quantity::BytesOf<OptixAabb>(1),
      AccountOf(contract::metric::MemoryKind::kStructures));
  if (!box.has_value()) {
    return std::unexpected(box.error());
  }
  const std::array emitted = {
      OptixAccelEmitDesc{
          .result = box->address(),
          .type = OPTIX_PROPERTY_TYPE_AABBS,
      },
  };
  return BuildAccel(gpu, options, inputs, ias, emitted).and_then([&] {
    return ReadBox(*box, gpu.stream);
  });
}

}  // namespace umbra::device::gpu::backend
