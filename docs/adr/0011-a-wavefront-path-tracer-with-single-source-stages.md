# A wavefront path tracer with single-source stages

Revised by docs/adr/0068-densities-are-typed-by-their-measure.md. The path
tracer is unidirectional. It builds its paths from the camera, with next
event estimation and MIS at each vertex. Its densities are typed by their
measure.

Revised by
docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md. The math
of a path is written once for both kinds of device. Its control flow is written
once for each. A GPU runs the stages over queues of a fixed capacity. A CPU
renders image tiles, and each thread runs the stages over a buffer of paths of
its own.

Built since this record: the path tracer of the GPU and the lights of the
sky. The GPU runs the stages as a wavefront over 2²⁰ paths, each stage an
OptiX launch (`src/device/gpu/backend/paths.h`). It no longer renders a
placeholder. A ray that leaves the scene adds the light of the domes and
distant lights it sees
(`include/umbra/render/backend/integrator/light_met.h`).

umbra's path tracer, the integrator, is a wavefront path tracer. Its work is
split into wavefront stages, joined by path queues. Each stage is written
once, in C++ that clang compiles for the CPU devices and nvcc for the GPU
devices.

It is built in part (README, "Status"):

- A CPU device runs the path tracer.
- At each vertex, one light lights a path. The light is chosen with a
  probability proportional to its power (#883).
- The path goes on in a direction its BSDF draws, weighed against the
  lights by MIS. Russian roulette ends it (#884).
- The lights of the sky are decided and not built (#885).
- The path tracer of the GPU is decided and not built (#103). The GPU
  renders a placeholder that records the first hit.

A megakernel is a path tracer written as one function per path. It runs a
path's every step in one loop, from its camera ray through each bounce to
its last shadow ray. A megakernel has two costs on a GPU:

- The threads of a warp diverge as soon as their paths hit different
  materials or end at different bounces.
- The kernel's heaviest branch sets its register use. That register use
  limits how many warps run at once (Laine, Karras and Aila, "Megakernels
  Considered Harmful: Wavefront Path Tracing on GPUs", HPG 2013).

On a CPU, OSL shades in batches of points that share a shader
(docs/adr/0008-materials-cross-as-neutral-networks.md). One path at a time
never forms such a batch. Stages that each process a whole queue fix both.
They keep the threads of a stage on the same work, and they give shading
its batches. pbrt-v4 renders on the GPU this way (Pharr, Jakob and
Humphreys, *Physically Based Rendering*, 4th edition, 2023, chapter 15).

## The decision

### Stages joined by queues

- The path tracer runs as stages: generate camera rays, intersect, shade,
  trace shadow rays, and accumulate into the film. A stage reads the paths
  of its input queue. It writes the paths that go on into the queue of the
  next stage.
- A path's state is its ray, throughput, wavelengths
  (docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md) and
  bounce. The state lives in the queues, not on a thread's stack. Any
  thread of any stage can then take up a path.
- Each stage processes a whole queue, on every device. A device renders a
  batch of sample passes
  (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). It
  generates the camera rays of the batch's samples, and runs the stages
  until no path is left.
- The queues are in the device's own memory
  (docs/adr/0013-devices-render-from-their-own-memory.md). They are
  allocated outside the hot path
  (docs/adr/0003-no-allocations-on-the-hot-path.md). How many paths they
  hold is #102's to settle.
- A path's random numbers depend on its pixel, its pass and its bounce.
  They do not depend on where the path sits in a queue, or on which thread
  takes it. So the image does not depend on the order in which the stages
  process their queues.

### Single-source stages

- Each stage is written once, as `UMBRA_HOST_DEVICE` C++
  (`include/umbra/base/core/single_source.h`). Under nvcc that macro is
  `__host__ __device__`. On a CPU device, a stage iterates over its queue
  on the device's oneTBB arena. On a GPU, a stage is a CUDA kernel.
- Two stages have one implementation per backend, behind the same queues:
  - intersection, by Embree on the CPU and OptiX on the GPU;
  - OSL shading, batched on the CPU and through OSL's OptiX path on the
    GPU.
- Code shared by both backends holds to what nvcc accepts and the hot path
  allows. It has no exceptions, no virtual calls, no allocations, no locks,
  and no host-only library. Imath's `IMATH_HOSTDEVICE` functions are
  allowed (docs/adr/0019-imath-is-the-math-framework.md).
- Every stage compiles with nvcc from its first commit. It does so on the
  CPU slice too, where it runs on no GPU. Code that only a CPU accepts then
  cannot slip into a stage.

## Considered options

- **A megakernel on every device.** It is the simplest to write, and it
  keeps a path's state in registers. On a GPU its warps diverge, and its
  occupancy falls with its heaviest branch. On a CPU it forms no batches
  for OSL.
- **A wavefront on the GPU and a megakernel on the CPU.** Each backend
  would run the path tracer best suited to it. But every feature would be
  written twice. Two copies of an algorithm drift apart in rounding and in
  edge cases. A CPU device and a GPU device would then not render the same
  image from the same render data, which the films they merge need.
- **CPU stages written with SIMD by hand, or in ISPC.** They could be
  faster than compiled C++. But they would be a second copy of each stage,
  as above. ISPC also adds a compiler that nvcc does not replace.
- **An own BVH and an own traversal, shared by both backends.** Embree and
  OptiX build and traverse theirs faster than umbra would. OptiX's
  traversal runs on the GPU's ray-tracing cores.

## Consequences

- A feature of the path tracer is written once and runs on both kinds of
  device. Such a feature is an emitter, a primitive or a render var.
- The CPU gives up hand-written SIMD beyond what Embree and OSL provide.
  Paths carry four wavelengths, which compiled C++ maps onto a SIMD
  register of four floats.
- The path tracer is tested without a GPU. The CPU slice runs the same
  stages that the GPU runs, and CI compiles them with nvcc.
- Every device holds queues besides its render data and its films. The
  queues are sized outside the hot path. A megakernel keeps a path's state
  in registers. Here the state is written to memory and read back between
  stages.
- Each stage draws its own line between what allocates and what does not.
  The hot path is each stage's work on the paths of its queue. The
  scheduler hands a queue's paths out to a device's threads, outside the
  hot path, as it hands out a batch's rows today.
