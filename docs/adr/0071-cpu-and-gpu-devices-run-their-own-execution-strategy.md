# CPU and GPU devices run their own execution strategy, and share the math

Revised by
docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md.
A batch gains a third limit: the device must finish it before the others
finish the rest. Once every device shows a time, the share of the passes
at hand follows each device's rate. A device's time lasts the run.

Revised by
docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md: a thread of a CPU
device keeps its image tile for all of its passes, in steps of 16.

Revised by
docs/adr/0092-the-cpus-path-buffer-grows-with-its-data.md: a thread's
buffer of paths holds what its paths need, and is not sized to stay in the
core's L2.

Revised by
docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md: the section
"A batch lasts about 100 ms on every device" no longer holds. A device takes
zones of image tiles, sized by its share of the work at hand and by what it
finishes in time.

Revised by
docs/adr/0096-a-run-uses-one-kind-of-device.md: no frame is shared by a CPU
device and a GPU, and the `device-share` hint goes.

Built since this record: the lights of the sky. A ray that leaves the scene
adds the light of the domes and distant lights it sees, weighed by MIS
(`include/umbra/render/backend/integrator/light_met.h`).

This decision revises four records:

- docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md. Under
  ADR 0011, every stage of the path tracer, and the queues between them,
  were one code on every device. The math of a path stays single-source.
  How a device walks its paths through that math does not.
- docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md, whose
  batch sizes were a constant per kind of device.
- docs/adr/0036-frames-render-one-after-another.md. Under ADR 0036, only a
  device that runs out of memory at a commit sits the run out. A GPU that
  fails as it renders made its render node leave the run. Now that GPU sits
  the run out too, and its passes go back to the coordinator.
- docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md.
  Under ADR 0066, all of a path but the trace of its rays is the same code
  on both kinds of device. The path queues belong to the rendering modules.

Some of this decision is built:

- A batch lasts about 100 ms on every device.
- A CPU device renders its batches in image tiles. Each thread carries an image
  tile's paths through the stages of the path tracer, in a buffer of its own
  (#883, #884).
- A GPU device runs the path tracer as a wavefront over paths of a fixed
  capacity (#103). A render uses every CPU node and every usable GPU, and
  they share each frame.
- A GPU's host thread sleeps while a batch runs. `BM_Render` measures the
  CPU alone, the GPU alone and both over one counter. A run ends with the
  `device-share` hint (#877). Each device counts the rays it traces, and
  `BM_Render` reports rays per second beside samples per second (#1104).
- A GPU that fails as it renders sits the run out, and the passes it lost
  go back to the coordinator (#878).

The rest is decided and not built: the lights of the sky (#885), and what
the other issues of map #873 build.

## Why

A CPU and a GPU are fast at different things:

- A GPU hides the latency of memory behind thousands of threads in flight.
  It loses most when the threads of a warp diverge. It wants long queues of
  paths that each stage takes whole. That is the wavefront of Laine, Karras
  and Aila ("Megakernels Considered Harmful: Wavefront Path Tracing on
  GPUs", HPG 2013).
- A CPU has a few dozen threads, each with deep caches. It loses most when
  its working set leaves them. Take a queue of a million paths in its main
  memory, written and read back by every stage. It costs the CPU bandwidth
  that a GPU's memory has and a CPU's does not.

ADR 0011 gave both the GPU's shape. It did so to write every feature once,
and to keep the two kinds of device from drifting apart in rounding and edge
cases. The drift it feared lives in the math: a sample warped differently, a
density in another measure, a missing cosine. The order in which paths visit
the stages changes no estimate. A path's random numbers depend on its pixel,
its pass and its bounce only.

Across devices, ADR 0021 already balances the load. Each device pulls
batches of passes from one counter, and the faster device comes back more
often. A cluster's coordinator hands each render node blocks of passes sized
by its measured rate
(docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md). The
coordinator knows nothing of the devices that render them. What is left is
inside a device, and at the seams: how large a batch is, and what a device
that fails does to the others.

## The decision

### The math is shared; the control flow is each backend's

- **Single-source, written once**:
  - sampling;
  - the camera;
  - the pixel filter and the film's accumulation;
  - the BSDFs and the materials;
  - the lights and their sampling;
  - the MIS weights;
  - the spectral transport
    (docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md);
  - the densities (docs/adr/0068-densities-are-typed-by-their-measure.md).

  Each is a function of one path, `UMBRA_HOST_DEVICE`. Each follows the
  rules of ADR 0011, and lives in the modules of
  docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md.
- **Each backend's own**:
  - how its paths are laid out in memory;
  - how they are queued;
  - how the stages are scheduled over its hardware;
  - the trace of a ray, Embree's on a CPU and OptiX's on a GPU, as before.

  This code lives with its backend, in `src/device/cpu/` and
  `src/device/gpu/`, the path queues included. `integrator` keeps what one
  path computes at each stage, which both backends call.
- A render on `cpu0` and one on `gpu0` still match within noise. The device
  agreement tests of `tests/render/backend/integrator/` keep them so.

### A GPU device runs a wavefront

- A GPU device's paths live in arrays in the GPU's memory, with queues of
  their indices between the stages. They have a fixed capacity of paths in
  flight, 2²⁰, as pbrt-v4's do. A path takes 276 bytes, so the paths take
  276 MiB. The capacity does not depend on the size of the image or of the
  batch. The paths are allocated at the device's first render
  (docs/adr/0003-no-allocations-on-the-hot-path.md).
- A batch's samples are numbered pass after pass. A wave takes as many as
  the paths hold: whole passes when a pass fits, or a part of one pass. So
  a product of more pixels than the paths renders in more waves.
- Each stage is an OptiX launch of a ray generation program on the device's
  stream:
  1. the wave's counters, in one thread;
  2. the camera rays;
  3. the intersection;
  4. the shading, which draws a light and the next bounce;
  5. the shadow rays;
  6. the paths left after the bounces: each runs to its end in one thread;
  7. the film's accumulation.

  Stages 3 to 5 run `kWavefrontBounces` times, 8. A stage takes the paths
  still going from the queue the stage before filled. Each launch is as
  wide as the wave, and a thread past the queue's length returns. The
  queues' lengths stay in the GPU's memory, so the host never reads them.
  Stage 6 bounds the launches of a wave without knowing how many paths go
  on, and few paths are left after 8 bounces.
- The host waits once per batch, never between stages.
- Samples of one pixel, from different passes of a batch, may be in flight
  at once and end in any order. The film's accumulation reads a pixel's mean
  and writes it back. So it must never run on one pixel from two threads at
  a time. A wave holds each pixel the same number of times, and stage 7
  folds them into the film in one thread a pixel. Three ways were measured,
  each with stages 1 to 6 alike:
  - **A, chosen**: each wave folds its samples into the film, one thread a
    pixel.
  - **B**: one thread a pixel adds each wave's samples to a sum per pixel
    over the batch. One more launch folds the sums into the film at the
    batch's end. The sums take 48 bytes a pixel.
  - **C**: each path adds its sample to its pixel's sum with atomics. The
    sums are folded at the batch's end, as in B.

  `BM_Render` measured them on an RTX 5070 Ti, driver 620.73, in the
  release build. Each figure is the median of 4 to 6 runs of 3 repetitions, in
  millions of samples per second. The runs of the three alternated, with a
  load average of 1 to 25 on 64 threads, from other work.

  | case                     | A     | B     | C     |
  | ------------------------ | ----- | ----- | ----- |
  | plane, 512², 16 passes   | 331.2 | 325.6 | 309.3 |
  | plane, 512², 256 passes  | 366.5 | 365.6 | 345.3 |
  | plane, 1080p, 16 passes  | 335.5 | 318.6 | 305.0 |
  | plane, 1080p, 256 passes | 357.9 | 349.4 | 332.5 |
  | cloud, 512², 16 passes   | 249.8 | 246.9 | 238.0 |
  | cloud, 512², 256 passes  | 270.1 | 269.3 | 259.0 |
  | cloud, 1080p, 16 passes  | 270.3 | 260.2 | 252.1 |
  | cloud, 1080p, 256 passes | 286.7 | 281.2 | 271.1 |

  The cases write one var, color. With four vars, A leads B by −0.3% to 5%
  and C by 4% to 12%, as with one. A is the fastest, or level with B within
  the runs' spread, in every case. It needs no sums and no fold. C is the
  slowest: twelve atomics a sample cost more than a thread that sums a
  pixel's samples in order.
- Sorting paths by material before shading is left until it is measured.

### The driver allocates in each launch

- umbra's code allocates nothing as a GPU renders a batch, on the host or
  on the GPU. `optixLaunch` allocates on the host, inside the driver: 6
  times a launch, with driver 620.73. A wave takes 28 launches. `BM_Render`
  renders the plane at 512², 16 passes, in 2 batches of 5 waves in all:
  140 launches, and 842 allocations. With 100 more launches a wave, it
  counts 3,000 more.
- A launch hands a stage's paths to the GPU's threads. Like oneTBB's hand-out of
  a CPU's image tiles, it is the scheduler's work, outside the hot path of
  docs/adr/0003-no-allocations-on-the-hot-path.md. No sample allocates.
- A CUDA graph would launch a wave's stages in one call. But `optixLaunch`
  cannot be captured into one: the capture fails with
  `OPTIX_ERROR_CUDA_ERROR`.

### A CPU device renders image tiles, each through a wavefront of its own

- A batch's data window is cut into square image tiles, 16×16 pixels to start.
  oneTBB's `parallel_for` hands the image tiles to the threads of the device's
  arena, balanced by its work stealing. Each thread renders every pass of the
  batch in its image tile. The image tile's size is a constant, tuned by a
  benchmark that sweeps 8 to 64. No option on the command line sets it.
- Each thread of the arena holds a buffer of paths, as a structure of arrays.
  The buffer is allocated on the thread's NUMA node as the product starts
  (docs/adr/0064-allocation-is-placed-by-the-thread-and-counted-by-the-device.md).
  An image tile's paths run through the stages over that buffer until none is
  left. The buffer is sized to stay in the core's L2. No path crosses a thread,
  and no queue is shared.
- The camera rays are intersected in packets of 8, by `rtcIntersect8` with
  `RTC_RAY_QUERY_FLAG_COHERENT`. A packet holds the rays of a block of 4 × 2
  pixels, so an image tile's paths start in that order. The flag selects
  Embree's traversal by frustum, which only BVHs without motion blur have.
  Without the flag, packets gain on `forest` alone, and half as much.
- The bounce rays are intersected by `rtcIntersect1`, and the shadow rays by
  `rtcOccluded1`, in a loop over the buffer. They are not coherent.
- Prototypes were measured on a Threadripper PRO 3975WX (AVX2, 64 threads),
  in the release build (#1208). Each figure is the median time of a render,
  in milliseconds. `BM_Render` renders 512² pixels in 16 passes, 30 times.
  `forest` is the render phase of the macro scene, 20 times. The runs of the
  four alternated.

  | camera rays                    | plane | cloud | forest |
  | ------------------------------ | ----- | ----- | ------ |
  | `rtcIntersect1`                | 62.6  | 158.4 | 258.5  |
  | `rtcIntersect8`, no flag       | 61.8  | 158.1 | 234.8  |
  | coherent, 8 × 1 pixels         | 59.6  | 156.7 | 212.7  |
  | coherent, 4 × 2 pixels, chosen | 59.6  | 153.7 | 210.9  |
- The SIMD is the compiler's, over the four wavelengths of a path and the
  buffer's arrays, plus Embree's and OSL's own. Explicit SIMD is evaluated
  apart, against this baseline, once the path tracer renders.
- The image tile's buffer is the batch that OSL's batched shading needs
  (docs/adr/0008-materials-cross-as-neutral-networks.md).

### A batch lasts about 100 ms on every device

- A device's first batch of a product is one pass, to measure the device.
  From then on, its batch is 100 ms over its time per pass. An exponential
  moving average smooths that time. A batch is at least one pass, and never
  more than the device's feed holds at hand. The constants
  `kPassesPerBatch` and `kPassesPerLaunch` go.
- While D devices take from a product's passes, a batch is also at most one
  part in 2D of those at hand, whatever the device's speed. Without this
  limit, the first device to come back takes every pass a product has left
  when they last it under 100 ms. The other devices then wait. `BM_PassTail`
  (#876) measures occupancies far below those of batches of 4 passes.
- 100 ms amortizes a launch, and a batch's pass over the film. It also keeps
  the tail of a product within about one batch. The tail is the time the
  devices wait for the last batches.
- The pull of ADR 0021 stays the balancer. No device is given a share of the
  passes computed from its speed.

### A GPU's host thread waits without spinning

- The GPU module makes each device's context with
  `cudaDeviceScheduleBlockingSync`. So the device's host thread sleeps while
  a batch runs. The thread leaves its core to the CPU device's arena, the
  sync of the next frame and the render node's outbox. No core is reserved
  for it.

### A GPU that fails as it renders sits the run out

- A GPU device's render may fail by a CUDA or OptiX error other than running
  out of memory. The device then sits out the rest of the run and logs why.
  A device that runs out of memory at its commit does the same (ADR 0036).
- The passes the device rendered since it last handed its film over are lost
  with its film. The render node sends their ranges to the coordinator
  (`kPassesLost`). The coordinator's ledger returns them, as it returns a
  lost render node's passes. The render node renders on with its other
  devices. A render node left with no device leaves the run, as now.
- A CPU device that fails is a bug of umbra's, and stops the run.

### An image is the same up to rounding, on one device too

- Pass `s` of pixel `p` draws the same samples on every device. The films
  merge in a fixed order. So the image is the same up to rounding from run
  to run, as it was with several devices.
- With one device, the image was the same bit for bit (ADR 0021), and it no
  longer is. A batch's size now follows the time its device measured. A
  running mean rounds by how the passes were cut into batches.
- There is no mode that makes an image the same bit for bit. It would need
  batches of a fixed size and a static split of the passes, which ADR 0021
  rejected.

### Whether a device paid off is measured, and said

- `BM_Render` renders a product three ways: on the CPU alone, on the GPU
  alone, and on both over one `PassCounter`. It reports samples and rays per
  second, the devices' occupancy, their time waiting for work, and
  allocations. The GPU's utilization and memory bandwidth are measured with
  Nsight Systems and perf, not in code.
- A run may end with the `device-share` hint
  (docs/adr/0025-a-run-ends-with-measured-hints.md). The hint shows when a
  device rendered too small a share of the passes to pay for itself. It
  names the `--devices` that leaves that device out. umbra never leaves a
  device out on its own.

## Considered options

- **Keep ADR 0011's single-source stages and queues on every device.** It is one
  code. But a CPU would stream every stage's paths through main memory, and its
  image tiles could not stay in its caches.
- **A megakernel on the CPU, one path at a time per thread.** It keeps a
  path in registers. But it forms no batches for OSL. It leaves Embree's
  streams and the compiler's SIMD nothing to work on.
- **Two path tracers, each written for its device, sharing nothing.** It is
  the fastest on paper. But every feature is written twice, with the drift
  ADR 0011 feared.
- **Shares of the passes computed from each device's measured speed.** The
  pull of ADR 0021 already gives each device what it can render. The pull
  needs no model of a device that changes speed as it renders.
- **Splitting a pass's pixels between a CPU and a GPU.** It needs a counter
  over two dimensions and overlapping films, for a gain no benchmark has
  shown. ADR 0021 rejected it. It comes back only with a benchmark.
- **A core reserved for each GPU's host thread.** It is a guess at a cost
  that the blocking wait removes. The benchmarks will say if it is needed.
- **A configurable image tile size or batch duration.** A user cannot know a
  good value (ADR 0040). So both are measured and fixed.

## Consequences

- A feature's math is written once. Its scheduling may be written twice, on
  a CPU and on a GPU. #102 and #103 are rewritten to this decision.
- The CPU device's render state gains a buffer of paths per thread. The GPU
  device's render state gains the queues of a fixed capacity.
- Batches change size as a product renders. `BatchLog`'s trace and the
  frame's figures show each device's batches and their durations.
- The protocol gains `kPassesLost`. A cluster runs one build
  (docs/adr/0031-a-cluster-runs-one-build-of-umbra.md). The protocol has no
  version (docs/adr/0057-the-protocol-has-no-version-of-its-own.md).
- A benchmark shows whether a heterogeneous render is faster than its
  fastest device. Nobody assumes it. When it is not faster, the run says so.
