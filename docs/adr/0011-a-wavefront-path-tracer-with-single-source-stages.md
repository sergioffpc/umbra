# A wavefront path tracer with single-source stages

Revised by docs/adr/0068-densities-are-typed-by-their-measure.md: the path
tracer is unidirectional, building its paths from the camera with next
event estimation and MIS at each vertex, and its densities are typed by
their measure.

Revised by docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md:
the math of a path is written once for both kinds of device, and its
control flow once for each. A GPU runs the stages over queues of a fixed
capacity; a CPU renders tiles, each thread running the stages over a buffer
of paths of its own.

umbra's path tracer, the integrator, is a wavefront path tracer: its work is
split into wavefront stages joined by path queues. Each stage is written once in
C++ that clang compiles for the CPU devices and nvcc for the GPU devices.

It is built in part (README, "Status"). A CPU device runs the path tracer. At
each vertex, a path is lit by one light, chosen with a probability
proportional to its power (#883). It goes on in a direction its BSDF draws,
weighed against the lights by MIS, until Russian roulette ends it (#884). The
lights of the sky are decided and not built (#885), and so is the path tracer
of the GPU (#103), which renders a placeholder that records the first hit.

A path tracer written as one function per path, a megakernel, runs a
path's every step, from its camera ray through each bounce to its last
shadow ray, in one loop. On a GPU, the threads of a warp then diverge as
soon as their paths hit different materials or end at different bounces,
and the one kernel's register use, set by its heaviest branch, limits how
many warps run at once (Laine, Karras and Aila, "Megakernels Considered
Harmful: Wavefront Path Tracing on GPUs", HPG 2013). On a CPU, OSL shades
in batches of points that share a shader
(docs/adr/0008-materials-cross-as-neutral-networks.md), which one path at a
time never forms. Splitting the path tracer into stages that each process a
whole queue keeps the threads of a stage on the same work, and gives
shading its batches. pbrt-v4 renders on the GPU so (Pharr, Jakob and
Humphreys, *Physically Based Rendering*, 4th edition, 2023, chapter 15).

## The decision

### Stages joined by queues

- The path tracer runs as stages: generate camera rays, intersect, shade,
  trace shadow rays, and accumulate into the film. A stage reads the paths
  of its input queue and writes those that go on into the queue of the
  next.
- A path's state, its ray, throughput, wavelengths
  (docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md) and
  bounce, lives in the queues, not on a thread's stack, so a path can be
  taken up by any thread of any stage.
- Each stage processes a whole queue, on every device. A device renders a
  batch of sample passes
  (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md) by
  generating the camera rays of the batch's samples and running the stages
  until no path is left.
- The queues are in the device's own memory
  (docs/adr/0013-devices-render-from-their-own-memory.md), and are
  allocated outside the hot path
  (docs/adr/0003-no-allocations-on-the-hot-path.md). How many paths they
  hold is #102's to settle.
- A path's random numbers depend on its pixel, its pass and its bounce, not
  on where it sits in a queue or on which thread takes it, so the image
  does not depend on the order in which the stages process their queues.

### Single-source stages

- Each stage is written once, as `UMBRA_HOST_DEVICE` C++
  (`include/umbra/core/single_source.h`): `__host__ __device__` under
  nvcc. On a CPU device, a stage iterates over its queue on the device's
  oneTBB arena; on a GPU, it is a CUDA kernel.
- Two stages have one implementation per backend, behind the same queues:
  intersection, by Embree on the CPU and OptiX on the GPU, and OSL shading,
  batched on the CPU and through OSL's OptiX path on the GPU.
- Code shared by both backends holds to what nvcc accepts and the hot path
  allows: no exceptions, no virtual calls, no allocations, no locks, and no
  host-only library. Imath's `IMATH_HOSTDEVICE` functions are allowed
  (docs/adr/0019-imath-is-the-math-framework.md).
- Every stage compiles with nvcc from its first commit, on the CPU slice
  too, where it runs on no GPU, so that code only a CPU accepts cannot slip
  into it.

## Considered options

- **A megakernel on every device.** It is the simplest to write, and it
  keeps a path's state in registers. On a GPU its warps diverge and its
  occupancy falls with its heaviest branch; on a CPU it forms no batches
  for OSL.
- **A wavefront on the GPU and a megakernel on the CPU.** Each backend
  would run the path tracer best suited to it, but every feature would be
  written twice, and two copies of an algorithm drift apart in rounding
  and in edge cases: a CPU device and a GPU device would not render the
  same image from the same render data, which the films they merge need.
- **CPU stages written with SIMD by hand, or in ISPC.** They could be
  faster than compiled C++, but they would be a second copy of each stage,
  as above, and ISPC adds a compiler that nvcc does not replace.
- **An own BVH and an own traversal, shared by both backends.** Embree and
  OptiX build and traverse theirs faster than umbra would, and OptiX's
  traversal runs on the GPU's ray-tracing cores.

## Consequences

- A feature of the path tracer, an emitter, a primitive or a render var, is
  written once and runs on both kinds of device.
- The CPU gives up hand-written SIMD beyond what Embree and OSL provide.
  Paths carry four wavelengths, which compiled C++ maps onto a SIMD
  register of four floats.
- The path tracer is tested without a GPU: the CPU slice runs the same
  stages that the GPU runs, and CI compiles them with nvcc.
- Every device holds queues besides its render data and its films, sized
  outside the hot path. A path's state is written to memory and read back
  between stages, which a megakernel keeps in registers.
- What allocates and what does not is drawn per stage: the hot path
  is each stage's work on the paths of its queue; the hand-out of a queue's
  paths to a device's threads, like the hand-out of a batch's rows today,
  is the scheduler's, outside it.
