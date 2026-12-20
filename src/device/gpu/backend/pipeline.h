// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The OptiX pipeline that a GPU renders with. It holds the path tracer's
// programs (wavefront.cu), compiled from their PTX and linked with OptiX's
// traversal. It also holds the shader binding table, which tells
// OptiX which program runs for which hit. Every launch of a GPU device runs
// the pipeline. This file explains how a GPU traces a ray.
//
// OptiX's model. A ray tracing pipeline is a handful of programs. The driver
// compiles them together with its own traversal code. A launch runs a grid
// of W × H × D threads:
// 1. Each thread runs the ray generation program. The program builds a ray
//    and calls optixTrace. Each stage of the wavefront is a ray generation
//    program of its own (paths.h), and a launch runs one stage. The ray has an
//    origin o and a direction d in world space, an interval [t_min, t_max] of
//    the ray parameter t, and a time.
// 2. OptiX walks the traversable graph. It finds every primitive that the
//    ray meets at o + t·d with t in the interval:
//    a. The RT cores intersect triangles in hardware.
//    b. An intersection program, which umbra writes, intersects each custom
//       primitive whose box the ray enters.
//    c. Each candidate hit narrows t_max, so the hit kept is the nearest.
// 3. When traversal ends, the closest-hit program of the nearest hit runs.
//    The miss program runs when there is no hit.
//
// An any-hit program could reject a candidate, for alpha cut-outs. It is
// disabled here, so every candidate is accepted. Results return to the
// caller of optixTrace in payload registers. umbra uses two 32-bit payload
// values: the slot of the ray's path, where the closest-hit program writes
// the hit, and whether the ray met something. An intersection program hands
// values to the closest-hit program in attribute registers. umbra uses
// three: the shape's normal.
//
// The traversable graph is made of acceleration structures and transforms.
// Each acceleration structure is a BVH over bounding boxes. Many instances
// share one GAS. See include/umbra/device/memory/accel_update.h for BVHs, and
// for when one is built, refitted or rebuilt. The graph has three kinds of
// node:
// 1. The IAS (instance acceleration structure) is the root. It is a BVH in
//    world space over the instances of every prototype, and of every light
//    with a shape. Each instance carries:
//    - a 3×4 object-to-world matrix M;
//    - an instance id, the prim's id, which the programs read back with
//      optixGetInstanceId;
//    - a visibility mask;
//    - an SBT offset;
//    - the handle of its child.
// 2. A motion transform is the child of an instance that moves within the
//    shutter. It holds N keys of M, spaced equally over the shutter's times
//    0 to 1 (accel.h). OptiX interpolates them linearly, element by element,
//    at the ray's time.
// 3. A GAS (geometry acceleration structure) is a leaf. It is a BVH in object
//    space over a prototype's triangles, or over the one box that bounds a
//    light's shape. A GAS that deforms within the shutter has one array of
//    points per motion key. OptiX interpolates each point linearly in time.
//
// Entering an instance or a motion transform maps the ray into its child's
// space:
//
//   o' = M⁻¹·o,  d' = M⁻¹·d
//
// OptiX does not renormalize d', so a hit's t is the same in object and world
// space. Camera rays have a unit direction in world space
// (include/umbra/render/backend/camera/camera_rays.h). So t is the hit's
// distance in meters. A normal n found in object space reaches world space as
// (M⁻¹)ᵀ·n (see include/umbra/base/math/transform.h). The graph is at most
// three levels deep: IAS, motion transform, GAS. The pipeline's stacks are
// sized for that depth. include/umbra/render/frontend/delegate/motion.h
// explains motion blur itself: the shutter, and how a transform's samples are
// spaced.
//
// The shader binding table (SBT) is an array of records in the GPU's memory.
// Each record is a header of OPTIX_SBT_RECORD_HEADER_SIZE bytes that names a
// program group. Data of the program's own may follow, and here there is
// none. A hit runs the hit group of record
//
//   i = sbt_offset + g · s + o
//
// with:
// - sbt_offset, the instance's SBT offset;
// - g, the index of the GAS's build input that holds the primitive;
// - s, the stride that optixTrace is given;
// - o, the offset that optixTrace is given.
//
// Every GAS has one build input, so g = 0. The programs trace with s = 1 and
// o = 0. So i is the instance's SBT offset: kTriangleHitGroup for a
// prototype, and kLightHitGroup for a light (accel.h). A miss runs the miss
// record that optixTrace names. Here it is the only one.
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

#pragma once

#include <driver_types.h>
#include <optix_types.h>

#include <array>
#include <cstdint>

#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/bridge/optix/owners.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// The stages of the wavefront, each a ray generation program of
// wavefront.cu (paths.h). A launch runs one of them.
enum class Stage : std::uint8_t {
  // Starts the next wave of the batch, in one thread.
  kWave,
  // Casts each path's camera ray.
  kCamera,
  // Traces the ray of each path that goes on.
  kIntersect,
  // Shades each hit, and draws a light and the next bounce.
  kShade,
  // Traces the shadow rays.
  kShadow,
  // Carries each path still going to its end.
  kFinish,
  // Folds the wave's samples into the device film.
  kGather,
};

// The count of stages, and so of ray generation programs.
inline constexpr std::size_t kStages = 7;

// The program groups of the pipeline, in the order of its SBT records:
// 1. a ray generation per stage, in the order of Stage;
// 2. the miss;
// 3. the hit group of triangles, at SBT offset kTriangleHitGroup of the hit
//    records (accel.h);
// 4. the hit group of the lights' shapes, at SBT offset kLightHitGroup.
inline constexpr std::size_t kProgramGroups = kStages + 3;

// The pipeline of a GPU and its SBT. A device compiles it once, at its first
// render, and keeps it for every render product after. It owns the module,
// the program groups, the linked pipeline and the SBT's records in the GPU's
// memory. It is moved, never copied. It must be destroyed while its GPU is
// current.
class Pipeline {
 public:
  // Compiles the programs on the GPU of `context`, and uploads the SBT on
  // `stream`. Compiling the PTX is slow next to a launch, so a device makes
  // its pipeline once. The driver caches what it compiled on disk. Fails
  // with OptiX's or CUDA's message.
  [[nodiscard]] static Result<Pipeline> Create(OptixDeviceContext context,
                                               cudaStream_t stream);

  // Launches a grid of `width` × `height` threads on `stream`, with the
  // LaunchParams at `params`, in the GPU's memory. Each thread runs the ray
  // generation program of `stage` once, at its launch index. The launch is
  // queued, and Launch returns before it runs. `params` must stay valid
  // until the stream has run it.
  [[nodiscard]] Result<void> Launch(Stage stage, CUdeviceptr params,
                                    std::uint32_t width, std::uint32_t height,
                                    cudaStream_t stream) const;

 private:
  Pipeline() = default;

  // The programs of wavefront.cu, compiled from their PTX.
  base::bridge::optix::Module module_;
  // A program group per entry point of the module, in the order of
  // kProgramGroups. The pipeline links them.
  std::array<base::bridge::optix::ProgramGroup, kProgramGroups> groups_;
  // The program groups linked with OptiX's traversal, with sized stacks.
  base::bridge::optix::Pipeline pipeline_;
  // The SBT's records in the GPU's memory, one per program group, in their
  // order. sbt_ points into it.
  base::bridge::cuda::DeviceBuffer records_;
  // Where the miss and hit records are within records_, and the ray
  // generation record of the first stage. A launch points the SBT at its
  // stage's record.
  OptixShaderBindingTable sbt_{};
};

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
