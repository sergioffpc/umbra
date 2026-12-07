// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// OptiX acceleration structures, as a GPU holds them, and how the GPU module
// builds them: the GASes of prototypes and of lights' shapes, and the IAS
// over their instances, which every ray of a launch traverses. An
// acceleration structure is a BVH over bounding boxes; see
// include/umbra/device/accel_update.h for BVHs and for when one is built,
// refitted or rebuilt, and pipeline.h for the traversable graph a ray walks
// and how motion keys are interpolated.

#ifndef UMBRA_DEVICE_GPU_BACKEND_ACCEL_H_
#define UMBRA_DEVICE_GPU_BACKEND_ACCEL_H_

#include <driver_types.h>
#include <optix_types.h>

#include <chrono>
#include <cstdint>
#include <span>
#include <string_view>

#include "support.h"
#include "umbra/core/safety.h"
#include "umbra/ext/cuda/owners.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// The builds and refits of a device's GASes during one commit, as
// BuildAccel counts them into the commit's figures (see
// include/umbra/device/commit_figures.h).
struct BuildTally {
  // The GASes built anew.
  std::uint64_t builds = 0;
  // The GASes refitted.
  std::uint64_t refits = 0;
  // The time of both, each from its sizing to the end of the wait for it.
  std::chrono::duration<double> time{};
};

// The GPU a device works on, as its builds need it: borrowed from the
// device, which owns the context, the stream and the tally and outlives
// every build.
struct Gpu {
  // The device's OptiX context, which builds run on.
  OptixDeviceContext context;
  // The device's stream, which builds and uploads are queued on, in order.
  cudaStream_t stream;
  // "gpu0", for the messages.
  std::string_view name;
  // What its GAS builds count themselves into; null for a build not
  // counted there, as the IAS's.
  BuildTally* UMBRA_NULLABLE tally;
};

// The visibility masks of the instances of the IAS, one bit each: a ray
// meets an instance only when the mask it is traced with and the
// instance's share a bit. Geometry and lights have a bit of their own, so a
// ray can be traced to see one and not the other; the placeholder's rays
// see both.
inline constexpr std::uint32_t kGeometryMask = 1U << 0U;
inline constexpr std::uint32_t kLightMask = 1U << 1U;

// The SBT offsets of the instances of the IAS, the index of their hit
// record: the hit group of triangles, then that of the lights' shapes
// (pipeline.h).
inline constexpr std::uint32_t kTriangleHitGroup = 0;
inline constexpr std::uint32_t kLightHitGroup = 1;

// The time at which motion begins and ends, the shutter's open and close,
// in OptiX's time: the motion keys of a GAS or of a motion transform are
// equally spaced over it, and a ray's time, from 0 to 1, falls within it.
// Outside it, OptiX holds the first or last key.
inline constexpr float kMotionBegin = 0.0F;
inline constexpr float kMotionEnd = 1.0F;

// An acceleration structure in a GPU's memory; none when its handle is 0.
// The handle points into `memory`, so it is valid only while `memory`
// holds it: a build anew replaces both, a refit keeps both.
struct AccelStructure {
  // The built structure, of the size OptiX asked for.
  ext::cuda::DeviceBuffer memory;
  // What an instance or motion transform points to, and what optixTrace
  // starts from for the IAS.
  OptixTraversableHandle handle = 0;
};

// Builds `accel` from `inputs`, as `options` say: anew, into memory of its
// own, or as an update (a refit) of what it holds, in place, which needs
// the same inputs but for moved points and a structure built with
// OPTIX_BUILD_FLAG_ALLOW_UPDATE. Waits for the build, so that the inputs
// may be freed when it returns. Counts the build, and its time, into the
// GPU's tally, if any. Fails with OptiX's or CUDA's message, and leaves
// `accel` as it was when a build anew fails.
[[nodiscard]] Result<void> BuildAccel(const Gpu& gpu,
                                      const OptixAccelBuildOptions& options,
                                      std::span<const OptixBuildInput> inputs,
                                      AccelStructure& accel);

// The options of a build of `flags` (OptixBuildFlags), as `operation`, with
// `keys` motion keys over the shutter (MotionOptions).
[[nodiscard]] OptixAccelBuildOptions BuildOptions(unsigned flags,
                                                  OptixBuildOperation operation,
                                                  std::uint32_t keys);

// The motion options of `keys` motion keys, equally spaced from
// kMotionBegin to kMotionEnd: no motion for fewer than two keys. They go
// with a deforming GAS's build and into a motion transform.
[[nodiscard]] OptixMotionOptions MotionOptions(std::uint32_t keys);

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_GPU_BACKEND_ACCEL_H_
