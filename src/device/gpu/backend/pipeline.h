// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The code that a GPU device runs on its GPU, compiled and ready to launch.
// This file explains how a GPU runs code at all, and how it finds what a ray
// meets with OptiX, NVIDIA's library for tracing rays. It owns what an OptiX
// pipeline, the shader binding table and the traversable graph are. What the
// programs compute, step by step, is in paths.h.
//
// How a GPU runs code. A program on the CPU keeps a few dozen threads busy,
// about one per core. A GPU starts thousands or millions of threads at once,
// and all run the same function. Such a function is called a kernel. The CPU,
// which is called the host, asks for it with one request, a launch, that says
// how many threads to run. Each thread asks for its own number, its launch
// index, and takes the piece of work with that number:
//
//   a launch of 6 threads, each running the same kernel
//
//     thread    0    1    2    3    4    5
//               ▼    ▼    ▼    ▼    ▼    ▼
//     path      0    1    2    3    4    5     one path each
//
// The threads of a launch run in no fixed order. The GPU has fewer cores than
// threads, so it starts the next threads as others end. The host does not wait
// for a launch. It adds the launch to the device's stream, a queue of requests
// that the GPU serves one after another
// (include/umbra/base/bridge/cuda/runtime.h). So a launch sees all that the
// launch before it wrote.
//
// The problem. A kernel that follows light has to find what a ray meets first,
// among millions of triangles. A tree of nested boxes, a BVH, lets the ray skip
// nearly all of them (include/umbra/device/memory/accel_update.h). The GPU has
// circuits made for this, its RT cores, which walk the tree and test triangles.
// But a BVH walk stops in the middle to run other code: one piece for a shape
// that is no triangle, another for the surface that the ray meets. So one
// function is not enough. The kernel has to come in pieces.
//
// The solution. OptiX splits the kernel into small functions, its programs.
// Each runs at one moment of a ray's walk, and OptiX calls it when that moment
// comes. umbra uses four of the kinds that OptiX has:
//
//   kind             when it runs                        umbra's
//   ray generation   first, once per thread of the       one for each stage of
//                    launch; it asks for the rays,       the path tracer
//                    if its stage needs any
//   intersection     when a ray enters the box of a      one, for the shapes of
//                    shape that is no triangle           the lights
//   closest hit      after the walk, for the nearest     one for triangles, one
//                    thing that the ray met              for lights' shapes
//   miss             after the walk, when the ray met    one
//                    nothing
//
// A pipeline is all of these programs, compiled together with OptiX's own code
// that walks the BVH. A launch of the pipeline picks one ray generation
// program, which plays the part of the kernel.
//
// How a ray is traced. A thread of a launch does this:
//
// 1. The ray generation program calls optixTrace with a ray. The ray has an
//    origin o and a direction d in world space, and a time within the shutter.
//    Its points are o + t·d, for t from t_min to t_max
//    (include/umbra/base/math/ray.h).
// 2. OptiX walks the boxes, and tests what it finds in them:
//    a. The RT cores test the ray against triangles.
//    b. An intersection program tests it against each light's shape whose box
//       the ray enters. It reports the t at which the ray meets the shape.
//    c. Each hit lowers t_max to its own t. What lies farther than that is no
//       longer tested. So the last hit kept is the nearest.
// 3. The walk ends. OptiX runs the closest-hit program of the hit that it kept,
//    or the miss program when it kept none.
// 4. optixTrace returns, and the ray generation program goes on.
//
//         ray generation ──▶ optixTrace ──▶ ┌ walk of the boxes ┐
//               ▲                           │  RT cores,        │
//               │                           │  intersection     │
//               │                           └──┬─────────────┬──┘
//               │                          hit ▼             ▼ no hit
//               └──────────────────────── closest hit        miss
//
// OptiX has a fifth kind of program, any-hit. It could refuse a hit, such as
// one on a hole in a leaf. umbra turns it off, so every hit counts.
//
// How the programs talk. They cannot call each other, so they pass values in
// registers of 32 bits:
//
// - The payload travels with the ray, from the ray generation program and back
//   to it. umbra uses two registers. One holds the number of the ray's path,
//   which tells the closest-hit program where to write the hit. The other says
//   in the end whether the ray met something.
// - The attributes go from the intersection program to the closest-hit program.
//   umbra uses three, for the normal of a light's shape.
//
// The traversable graph. This is what a ray walks: the boxes and shapes of the
// whole scene. A scene may show one chair a hundred times. The graph holds the
// chair's triangles once, and says a hundred times where a chair stands. The
// geometry held once is a prototype, and each place is an instance of it. The
// graph's nodes are of three kinds:
//
//   IAS ─┬─ instance: table   ─────────────────────────▶ GAS: table
//        ├─ instance: chair   ───────────┐
//        ├─ instance: chair   ───────────┴─────────────▶ GAS: chair
//        ├─ instance: ball    ──▶ motion transform ────▶ GAS: ball
//        └─ instance: lamp    ─────────────────────────▶ GAS: box of the lamp
//
// 1. The IAS, the instance acceleration structure, is the root. It is a BVH in
//    world space over the instances of every prototype, and of every light
//    with a shape: a sphere, a rect, a disk or a cylinder. An instance is a
//    small record that holds:
//    - a matrix M that carries the points of the prototype's own space, its
//      object space, to the world;
//    - an instance id, the id of the prototype or light, which the programs
//      read back with optixGetInstanceId;
//    - a visibility mask, which says which rays see it (accel.h);
//    - an SBT offset, which says which programs run when a ray meets it;
//    - the next node to walk.
// 2. A motion transform stands between an instance that moves within the
//    shutter and its geometry. It holds M at several moments, and OptiX blends
//    them at the ray's time (instances.h).
// 3. A GAS, a geometry acceleration structure, is a leaf. It is a BVH in object
//    space over the triangles of a prototype, or over the one box that holds a
//    light's shape. When the points of a prototype move within the shutter, the
//    GAS holds them at several moments, and OptiX blends each point in the same
//    way.
//
// A ray thus passes at most three nodes on its way down: the IAS, a motion
// transform and a GAS. umbra tells OptiX this depth, which sizes the memory
// that each thread needs for the walk. How a transform or a point is sampled
// over the shutter is in include/umbra/render/frontend/delegate/motion.h.
//
// Into an object's space. The triangles of a GAS are in object space, and the
// ray is in world space. So at each instance OptiX carries the ray into the
// object's space, by the inverse of M:
//
//   o' = M⁻¹(o),  d' = M⁻¹(d)
//
// OptiX does not bring d' back to length 1, so the t of a hit is the same in
// both spaces. Say a cube is scaled to twice its size, and a ray with a
// direction of length 1 meets it after 6 m. In the cube's space all is half as
// large. The hit is 3 units away, and d' is ½ long. So t is 3 / ½ = 6, as in
// the world. The rays of the camera and of the bounces have a direction of
// length 1 in world space, so their t is a distance in meters. A normal goes
// from object space to the world by a rule of its own
// (include/umbra/base/math/transform.h).
//
// The shader binding table. A table and a lamp need different programs. A table
// is made of triangles, which the RT cores test, and has a closest-hit program.
// A lamp has an intersection program, and a closest-hit program of its own. The
// shader binding table (SBT) tells OptiX which to run for what the ray meets.
// It is an array of records in the GPU's memory. Each record names a program,
// or the two programs of a light's shape. OptiX lets a record carry data for
// its programs too, and umbra's carry none:
//
//   records for      0              1                 2 to 6
//   ray generation   wave           camera            the other stages
//   miss             the miss
//   hits             triangles      lights' shapes
//
// The instance says which hit record is its own:
//
//   an instance of a prototype, SBT offset 0 ──▶ hit record 0
//   an instance of a light, SBT offset 1 ──────▶ hit record 1
//
// A launch names its ray generation record, and optixTrace names the miss
// record. A hit finds its record by the index
//
//   i = sbt_offset + g · s + o
//
// where sbt_offset is the instance's offset, and g counts the parts of a GAS
// that have programs of their own. The stride s and the offset o come from the
// call of optixTrace, and serve renderers with several kinds of ray. Each GAS
// of umbra has one part, so g is 0. The programs trace with s = 1 and o = 0. So
// i is the instance's offset: kTriangleHitGroup or kLightHitGroup (accel.h).
//
// From source to machine code. nvcc, NVIDIA's compiler, turns wavefront.cu into
// PTX as umbra is built. PTX is an assembly language that no GPU runs directly.
// The OptiX in the machine's driver compiles it for the GPU at hand, as a
// device renders for the first time. So one build of umbra runs on GPUs newer
// than itself.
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
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// The stages of the path tracer, in the order in which paths go through them
// (paths.h). Each is a ray generation program of wavefront.cu, and a launch
// runs one of them.
enum class Stage : std::uint8_t {
  // Starts the next wave of the step, a million paths or fewer, in one
  // thread.
  kWave,
  // Casts each path's camera ray.
  kCamera,
  // Traces the ray of each path that goes on.
  kIntersect,
  // Finds what each surface met sends on: it draws a point on a light, and
  // the ray of the next bounce.
  kShade,
  // Traces the shadow rays, which ask whether a surface sees its light.
  kShadow,
  // Carries each path still going to its end.
  kFinish,
  // Averages the wave's samples into the device film.
  kGather,
};

// The count of stages, and so of ray generation programs.
inline constexpr std::size_t kStages = 7;

// The count of program groups in the pipeline. A program group is what one SBT
// record names: one program, or the programs that work on one kind of hit, a
// hit group. The groups are in the order of the records:
// 1. a ray generation program per stage, in the order of Stage;
// 2. the miss program;
// 3. the hit group of triangles, at SBT offset kTriangleHitGroup of the hit
//    records (accel.h);
// 4. the hit group of the lights' shapes, at SBT offset kLightHitGroup.
inline constexpr std::size_t kProgramGroups = kStages + 3;

// The pipeline of a GPU and its SBT. A device compiles it once, before its
// first render, and keeps it for every render product after. It owns the
// module, the program groups, the linked pipeline and the SBT's records in the
// GPU's memory. It is moved, never copied. It must be destroyed while its GPU
// is current.
class Pipeline {
 public:
  // Compiles the programs for the GPU of `context`, and uploads the SBT on
  // `stream`. Compiling the PTX is slow next to a launch, so a device makes
  // its pipeline once. The driver keeps what it compiled on disk. Fails
  // with OptiX's or CUDA's message.
  [[nodiscard]] static Result<Pipeline> Create(OptixDeviceContext context,
                                               cudaStream_t stream);

  // The bytes of the SBT's records that Create uploads, which count with the
  // paths.
  [[nodiscard]] static base::quantity::Bytes RecordBytes();

  // Launches a grid of `width` × `height` threads on `stream`, with the
  // LaunchParams at `params`, in the GPU's memory. Each thread runs the ray
  // generation program of `stage` once. The launch joins the queue of the
  // stream, and Launch returns before it runs. `params` must stay valid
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
  // The program groups linked with OptiX's own code for the walk of the
  // boxes, with the memory each thread needs for its calls set.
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
