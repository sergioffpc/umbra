// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the GPU module builds the acceleration structures that its rays walk. An
// acceleration structure is a tree of nested boxes, a BVH, that lets a ray skip
// most of a scene (include/umbra/device/memory/accel_update.h). OptiX builds
// and walks two kinds (pipeline.h):
// - a GAS holds the geometry of a prototype, or of a light's shape;
// - the IAS holds the instances, which say where the GASes stand. Every ray
//   starts there.
//
// A build runs on the GPU. The host says where the triangles, the boxes or the
// instances lie in the GPU's memory, and gives OptiX memory for the result.
// OptiX returns a handle, a number that names the finished structure. An
// instance names its GAS by the handle, and a program names the IAS by its own.
//
// A structure can hold moving geometry. It then takes several copies of the
// points, called motion keys, each at one moment of the shutter. This file says
// at which moments. pipeline.h says how OptiX blends the keys at a ray's time.

#pragma once

#include <driver_types.h>
#include <optix_types.h>

#include <chrono>
#include <cstdint>
#include <span>
#include <string_view>

#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/spaces.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// The builds and refits of a device's GASes during one commit. BuildAccel
// counts them here, for the commit's figures
// (include/umbra/contract/metric/commit_figures.h).
struct BuildTally {
  // The GASes built anew.
  std::uint64_t builds = 0;
  // The GASes refitted.
  std::uint64_t refits = 0;
  // The time of the builds and refits. Each one runs from its sizing to the
  // end of the wait for it.
  std::chrono::duration<double> time{};
};

// What a build needs of the device it runs for. Gpu borrows all of it. The
// device owns the context, the stream and the tally, and outlives every build.
struct Gpu {
  // The device's OptiX context, which stands for its GPU in OptiX.
  OptixDeviceContext context;
  // The device's stream. It queues the builds and uploads, in order.
  cudaStream_t stream;
  // The device's name in messages, such as "gpu0".
  std::string_view name;
  // The tally that the GAS builds count themselves into. It is null for a
  // build not counted there, such as the IAS's.
  BuildTally* UMBRA_NULLABLE tally;
};

// The visibility masks of the instances of the IAS, one bit each. A ray carries
// a mask of 8 bits too, and meets an instance only when the two masks share a
// bit. A ray of the binary mask 01 would meet the geometry and pass through the
// lights' shapes, whose mask is 10. A path's rays and its shadow rays have
// every bit set, so they see both, as a CPU's do.
inline constexpr std::uint32_t kGeometryMask = 1U << 0U;
inline constexpr std::uint32_t kLightMask = 1U << 1U;

// The SBT offsets of the instances of the IAS. Each is the index of the record
// that names the programs for a hit on the instance: the first for triangles,
// the second for the lights' shapes (pipeline.h).
inline constexpr std::uint32_t kTriangleHitGroup = 0;
inline constexpr std::uint32_t kLightHitGroup = 1;

// The times at which motion begins and ends, in OptiX's time. They are the
// shutter's open and close. The motion keys of a GAS or of a motion
// transform are equally spaced between them. A ray's time, from 0 to 1,
// falls between them. Outside them, OptiX holds the first or the last key.
inline constexpr float kMotionBegin = 0.0F;
inline constexpr float kMotionEnd = 1.0F;

// An acceleration structure in a GPU's memory, or none when its handle is
// 0. The handle points into `memory`, so it is valid only while `memory`
// holds the structure. A build anew replaces both. A refit keeps both.
struct AccelStructure {
  // The built structure, of the size OptiX asked for.
  base::bridge::cuda::DeviceBuffer memory;
  // What an instance or motion transform points to, and what optixTrace
  // starts from for the IAS.
  OptixTraversableHandle handle = 0;
};

// Builds `accel` from `inputs`, as `options` say. The build is one of two:
// - a build anew, into memory of its own;
// - an update, or refit, of what `accel` holds, in place. It keeps the tree,
//   and fits the boxes to points that moved. It needs the same inputs but for
//   those points, and a structure built with OPTIX_BUILD_FLAG_ALLOW_UPDATE.
// Waits for the build, so that the inputs may be freed when it returns. Counts
// the build, and its time, into the GPU's tally, if there is one. The build
// also writes what `emitted` asks for, such as the box around everything, into
// the GPU memory that each entry names. Fails with OptiX's or CUDA's message. A
// build anew that fails leaves `accel` as it was.
[[nodiscard]] Result<void> BuildAccel(
    const Gpu& gpu, const OptixAccelBuildOptions& options,
    std::span<const OptixBuildInput> inputs, AccelStructure& accel,
    std::span<const OptixAccelEmitDesc> emitted = {});

// Builds `ias` over `inputs`, as `options` say, with BuildAccel, and gives the
// box of everything it holds over the whole shutter, which the build emits.
// Waits for the build and the box.
[[nodiscard]] Result<base::math::Boxf<base::math::World>> BuildBoxed(
    const Gpu& gpu, const OptixAccelBuildOptions& options,
    std::span<const OptixBuildInput> inputs, AccelStructure& ias);

// The options of a build of `flags` (OptixBuildFlags), as `operation`, with
// `keys` motion keys over the shutter (MotionOptions).
[[nodiscard]] OptixAccelBuildOptions BuildOptions(unsigned flags,
                                                  OptixBuildOperation operation,
                                                  std::uint32_t keys);

// The motion options of `keys` motion keys, equally spaced from
// kMotionBegin to kMotionEnd. Fewer than two keys give no motion. The
// options go with a deforming GAS's build, and into a motion transform.
[[nodiscard]] OptixMotionOptions MotionOptions(std::uint32_t keys);

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
