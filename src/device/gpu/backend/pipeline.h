// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The OptiX pipeline a GPU renders with: the placeholder integrator's
// programs (placeholder.cu), compiled from their PTX and linked with
// OptiX's traversal, and the shader binding table that tells OptiX which
// program runs for which hit. Every launch of a GPU device runs it; this
// file explains how a GPU traces a ray.
//
// OptiX's model. A ray tracing pipeline is a handful of programs that the
// driver compiles together with its own traversal code. A launch runs a
// grid of W × H × D threads; each runs the ray generation program, which
// builds a ray (origin o and direction d in world space, an interval
// [t_min, t_max] of the parameter t along it, and a time) and calls
// optixTrace. OptiX then walks the traversable graph and finds every
// primitive the ray meets at o + t·d with t in the interval: the RT cores
// intersect triangles in hardware, and an intersection program, written by
// umbra, intersects each custom primitive whose box the ray enters. Each
// candidate narrows t_max, so the hit kept is the nearest. When traversal
// ends, the closest-hit program of the nearest hit runs, or the miss
// program when there is none. The any-hit program, which could reject a
// candidate (alpha cut-outs), is disabled: every candidate is accepted.
// Results return to the caller of optixTrace in payload registers, here
// four 32-bit values (the distance t and the normal's x, y, z); an
// intersection program hands values to the closest-hit program in
// attribute registers, here three (the shape's normal).
//
// The traversable graph is made of acceleration structures, each a BVH
// over bounding boxes, and of transforms; many instances share one GAS
// (see include/umbra/device/accel_update.h for BVHs, and for when one is
// built, refitted or rebuilt):
//
// 1. The IAS (instance acceleration structure), the root, a BVH in world
//    space over the instances of every prototype and of every light with a
//    shape. Each instance carries a 3×4 object-to-world matrix M, an
//    instance id (the prim's id, which the programs read back with
//    optixGetInstanceId), a visibility mask, an SBT offset, and the handle
//    of its child.
// 2. A motion transform, the child of an instance that moves within the
//    shutter: N keys of M equally spaced over the times 0 to 1 of the
//    shutter (accel.h), which OptiX interpolates linearly, element by
//    element, at the ray's time.
// 3. A GAS (geometry acceleration structure), a leaf: a BVH in object space
//    over a prototype's triangles or over the one box that bounds a light's
//    shape. A GAS that deforms within the shutter has one array of points
//    per motion key, and OptiX interpolates each point linearly in time.
//
// Entering an instance or a motion transform maps the ray into its child's
// space: o' = M⁻¹·o and d' = M⁻¹·d, with d' not renormalized, so a hit's t
// is the same in object and world space. Since camera rays have a unit
// direction in world space (include/umbra/device/camera_rays.h), t is the
// hit's distance in meters. A normal n found in object space reaches world
// space as (M⁻¹)ᵀ·n (see include/umbra/device/transforms.h). The graph is
// at most three levels deep, IAS, motion transform, GAS, and the pipeline's
// stacks are sized for that depth. Motion blur itself, the shutter and how
// a transform's samples are spaced, is explained in src/delegate/motion.h.
//
// The shader binding table (SBT) is an array of records in the GPU's
// memory, each a header of OPTIX_SBT_RECORD_HEADER_SIZE bytes that names a
// program group, followed by data of the program's own (none here). A hit
// runs the hit group of record
//
//   i = sbt_offset + g · s + o,
//
// with sbt_offset the instance's, g the index of the GAS's build input
// that holds the primitive, s the stride and o the offset optixTrace is
// given. Every GAS has one build input, so g = 0, and the programs trace
// with s = 1 and o = 0: i is the instance's SBT offset, kTriangleHitGroup
// for a prototype and kLightHitGroup for a light (accel.h). A miss runs the
// miss record optixTrace names, here the only one.
//
// Sources:
// - Steven G. Parker, James Bigler, Andreas Dietrich, Heiko Friedrich,
//   Jared Hoberock, David Luebke, David McAllister, Morgan McGuire, Keith
//   Morley, Austin Robison and Martin Stich, "OptiX: A General Purpose Ray
//   Tracing Engine", ACM Transactions on Graphics 29(4) (SIGGRAPH 2010),
//   2010, doi:10.1145/1778765.1778803; the programmable pipeline and its
//   program kinds.
// - NVIDIA, "NVIDIA OptiX Programming Guide", for OptiX 9.1, the version
//   umbra is built with; the SBT's record index, motion transforms, motion
//   GASes and stack sizes.

#ifndef UMBRA_DEVICE_GPU_BACKEND_PIPELINE_H_
#define UMBRA_DEVICE_GPU_BACKEND_PIPELINE_H_

#include <driver_types.h>
#include <optix_types.h>

#include <array>
#include <cstdint>

#include "support.h"
#include "umbra/core/safety.h"
#include "umbra/ext/cuda/owners.h"
#include "umbra/ext/optix/owners.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// The program groups of the pipeline, in the order of its SBT records: the
// ray generation, the miss, then the hit groups of triangles and of the
// lights' shapes, which sit at the SBT offsets kTriangleHitGroup and
// kLightHitGroup of the hit records (accel.h).
inline constexpr std::size_t kProgramGroups = 4;

// The pipeline of a GPU and its SBT, compiled once, at a device's first
// render, and kept for every render product after it. It owns the module,
// the program groups, the linked pipeline and the SBT's records in the
// GPU's memory; it is moved, never copied, and must be destroyed while its
// GPU is current.
class Pipeline {
 public:
  // Compiles the programs on the GPU of `context` and uploads the SBT on
  // `stream`. Compiling the PTX is slow next to a launch (the driver caches
  // what it compiled on disk), so a device makes its pipeline once. Fails
  // with OptiX's or CUDA's message.
  [[nodiscard]] static Result<Pipeline> Create(OptixDeviceContext context,
                                               cudaStream_t stream);

  // Launches a grid of `width` × `height` × `depth` threads on `stream`,
  // with the LaunchParams at `params`, in the GPU's memory: each thread runs
  // the ray generation program once, at its launch index. The launch is
  // queued and this returns before it runs; `params` must stay valid until
  // the stream has run it.
  [[nodiscard]] Result<void> Launch(CUdeviceptr params, std::uint32_t width,
                                    std::uint32_t height, std::uint32_t depth,
                                    cudaStream_t stream) const;

 private:
  Pipeline() = default;

  // The programs of placeholder.cu, compiled from their PTX.
  ext::optix::Module module_;
  // A program group per entry point of the module, in the order of
  // kProgramGroups; the pipeline links them.
  std::array<ext::optix::ProgramGroup, kProgramGroups> groups_;
  // The program groups linked with OptiX's traversal, its stacks sized.
  ext::optix::Pipeline pipeline_;
  // The SBT's records in the GPU's memory, one per program group, in their
  // order: sbt_ points into it.
  ext::cuda::DeviceBuffer records_;
  // Where the ray generation, miss and hit records are within records_.
  OptixShaderBindingTable sbt_{};
};

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_GPU_BACKEND_PIPELINE_H_
