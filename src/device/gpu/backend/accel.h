// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// OptiX acceleration structures, as a GPU holds them, and how the GPU module
// builds them. A GAS holds the geometry of a prototype or of a light's shape.
// The IAS holds their instances. Every ray of a launch traverses the IAS. An
// acceleration structure is a BVH over bounding boxes. See
// include/umbra/device/memory/accel_update.h for BVHs, and for when one is
// built, refitted or rebuilt. See pipeline.h for the traversable graph a ray
// walks, and for how motion keys are interpolated.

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

// The GPU a device works on, as its builds need it. Gpu borrows from the
// device. The device owns the context, the stream and the tally, and
// outlives every build.
struct Gpu {
  // The device's OptiX context, which the builds run on.
  OptixDeviceContext context;
  // The device's stream. It queues the builds and uploads, in order.
  cudaStream_t stream;
  // The device's name in messages, such as "gpu0".
  std::string_view name;
  // The tally that the GAS builds count themselves into. It is null for a
  // build not counted there, such as the IAS's.
  BuildTally* UMBRA_NULLABLE tally;
};

// The visibility masks of the instances of the IAS, one bit each. A ray
// meets an instance only when the ray's mask and the instance's mask share
// a bit. Geometry and lights each have a bit of their own. A ray can thus
// see one and not the other. A path's rays and its shadow rays see both, as
// a CPU's do.
inline constexpr std::uint32_t kGeometryMask = 1U << 0U;
inline constexpr std::uint32_t kLightMask = 1U << 1U;

// The SBT offsets of the instances of the IAS. Each is the index of the
// instances' hit record. The hit group of triangles comes first, then the
// hit group of the lights' shapes (pipeline.h).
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
// - an update, or refit, of what `accel` holds, in place.
// An update needs the same inputs but for moved points. It needs a
// structure built with OPTIX_BUILD_FLAG_ALLOW_UPDATE. Waits for the build,
// so that the inputs may be freed when it returns. Counts the build, and
// its time, into the GPU's tally, if there is one. Fails with OptiX's or
// CUDA's message. A build anew that fails leaves `accel` as it was. The build
// writes the properties that `emitted` asks for, such as its box, into the
// GPU memory each names.
[[nodiscard]] Result<void> BuildAccel(
    const Gpu& gpu, const OptixAccelBuildOptions& options,
    std::span<const OptixBuildInput> inputs, AccelStructure& accel,
    std::span<const OptixAccelEmitDesc> emitted = {});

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
