# CPU and GPU devices run their own execution strategy, and share the math

This decision revises
docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md, under
which every stage of the path tracer, and the queues between them, were
one code on every device. The math of a path stays single-source; how a
device walks its paths through it does not. It revises
docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md, whose
batch sizes were a constant per kind of device, and
docs/adr/0036-frames-render-one-after-another.md, under which only a device
that runs out of memory at a commit sits the run out: a GPU that fails as
it renders, which made its render node leave the run, now sits it out too,
and its passes go back to the coordinator. And it revises
docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md,
under which all of a path but the trace of its rays is the same code on
both kinds of device, and the path queues belong to the rendering modules.

Of it, a batch lasts about 100 ms on every device. A CPU device renders its
batches in tiles, and each thread carries a tile's paths through the stages of
the path tracer in a buffer of its own (#883, #884). The rest is decided and
not built: the lights of the sky (#885), the GPU's path tracer (#103), and what
the other issues of map #873 build.

Until #103, a GPU device computes no light, so it must not share a frame with a
CPU device. Renders leave the GPUs out, with a warning, and refuse one that
`--devices` names.

## Why

A CPU and a GPU are fast at different things. A GPU hides the latency of
memory behind thousands of threads in flight, and loses most when the
threads of a warp diverge; it wants long queues of paths that each stage
takes whole, which is the wavefront of Laine, Karras and Aila
("Megakernels Considered Harmful: Wavefront Path Tracing on GPUs", HPG
2013). A CPU has a few dozen threads, each with deep caches, and loses most
when its working set leaves them; a queue of a million paths in its main
memory, written and read back by every stage, costs it bandwidth a GPU's
memory has and a CPU's does not.

ADR 0011 gave both the GPU's shape, to write every feature once and to keep
the two kinds of device from drifting apart in rounding and edge cases. The
drift it feared lives in the math: a sample warped differently, a density in
another measure, a missing cosine. The order in which paths visit the
stages changes no estimate: a path's random numbers depend on its pixel, its
pass and its bounce only.

Across devices, ADR 0021 already balances the load: each device pulls
batches of passes from one counter, and the faster comes back more often.
A cluster's coordinator hands each render node blocks of passes sized by its
measured rate (docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md)
and knows nothing of the devices that render them. What is left is inside a
device, and at the seams: how large a batch is, and what a device that fails
does to the others.

## The decision

### The math is shared; the control flow is each backend's

- **Single-source, written once**: sampling, the camera, the pixel filter
  and the film's accumulation, the BSDFs and the materials, the lights and
  their sampling, the MIS weights, the spectral transport
  (docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md), and the
  densities (docs/adr/0068-densities-are-typed-by-their-measure.md). Each is
  a function of one path, `UMBRA_HOST_DEVICE`, under the rules of ADR 0011
  and in the modules of
  docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md.
- **Each backend's own**: how its paths are laid out in memory, how they
  are queued, how the stages are scheduled over its hardware, and the trace
  of a ray, Embree's on a CPU and OptiX's on a GPU, as before. This code
  lives with its backend, in `src/device/cpu/` and `src/device/gpu/`, the
  path queues included; `integrator` keeps what one path computes at each
  stage, which both call.
- A render on `cpu0` and one on `gpu0` still match within noise; the
  device agreement test of `tests/integrator/` keeps them so.

### A GPU device runs a wavefront

- Its paths live in queues in the GPU's memory, of a fixed capacity of
  paths in flight, on the order of a million, as pbrt-v4's, whatever the
  size of the image or of the batch. They are allocated at the device's
  first render (docs/adr/0003-no-allocations-on-the-hot-path.md).
- A batch of passes is rendered in waves of pixel and pass up to that
  capacity. Each stage is a kernel on the device's stream: camera rays,
  intersection, shading, direct lighting and shadow rays, the next bounce,
  and the film's accumulation. The host waits once per batch, never
  between stages.
- Samples of one pixel, from different passes of a batch, may be in flight
  at once and end in any order, so the film's accumulation, which reads a
  pixel's mean and writes it back, must never run on one pixel from two
  threads at a time. How, by waves that hold each pixel once, by a sum per
  pixel over the batch that is folded into the film at its end, or by
  atomics, is settled in #103, by measuring.
- Sorting paths by material before shading is left until it is measured.

### A CPU device renders tiles, each through a wavefront of its own

- A batch's data window is cut into square tiles, 16×16 pixels to start,
  which oneTBB's `parallel_for` hands to the threads of the device's arena,
  balanced by its work stealing; each thread renders every pass of the
  batch in its tile. The tile's size is a constant tuned by a benchmark
  that sweeps 8 to 64, with no option on the command line.
- Each thread of the arena holds a buffer of paths, structure of arrays,
  allocated on its NUMA node as the product starts
  (docs/adr/0064-allocation-is-placed-by-the-thread-and-counted-by-the-device.md).
  A tile's paths run through the stages over that buffer until none is
  left. The buffer is sized to stay in the core's L2: no path crosses a
  thread, and no queue is shared.
- The intersection is `rtcIntersect1` in a loop over the buffer. Embree's
  packets of 4, 8 or 16 rays enter only where a benchmark shows they gain,
  for the coherent camera rays if anywhere.
- The SIMD is the compiler's, over the four wavelengths of a path and the
  buffer's arrays, and Embree's and OSL's own. Explicit SIMD is evaluated
  apart, once the path tracer renders, against this baseline.
- The tile's buffer is the batch OSL's batched shading needs
  (docs/adr/0008-materials-cross-as-neutral-networks.md).

### A batch lasts about 100 ms on every device

- A device's first batch of a product is one pass, to measure it. From
  then on its batch is 100 ms over its time per pass, smoothed by an
  exponential moving average, at least one pass and never more than its
  feed holds at hand. The constants `kPassesPerBatch` and
  `kPassesPerLaunch` go.
- While D devices take from a product's passes, a batch is also at most
  one part in 2D of those at hand, whatever the device's speed. Without it,
  the first device to come back takes every pass a product has left when
  they last it under 100 ms, and the others wait: `BM_PassTail` (#876)
  measures occupancies far below those of batches of 4 passes.
- 100 ms amortizes a launch and a batch's pass over the film, and keeps
  the tail of a product, the devices waiting for the last batches, within
  about one batch.
- The pull of ADR 0021 stays the balancer: no device is given a share of
  the passes computed from its speed.

### A GPU's host thread waits without spinning

- The GPU module makes each device's context with
  `cudaDeviceScheduleBlockingSync`, so that its host thread sleeps while a
  batch runs and leaves its core to the CPU device's arena, the sync of the
  next frame and the render node's outbox. No core is reserved for it.

### A GPU that fails as it renders sits the run out

- A GPU device whose render fails, by a CUDA or OptiX error other than
  running out of memory, sits out the rest of the run, as a device that
  runs out of memory at its commit does (ADR 0036), and logs why.
- The passes it rendered since it last handed its film over are lost with
  its film. The render node sends their ranges to the coordinator
  (`kPassesLost`), whose ledger returns them as it returns a lost render
  node's, and the node renders on with its other devices. A render node
  left with no device leaves the run, as now.
- A CPU device that fails is a bug of umbra's, and stops the run.

### An image is the same up to rounding, on one device too

- Pass `s` of pixel `p` draws the same samples on every device, and the
  films merge in a fixed order, so the image is the same up to rounding
  from run to run, as it was with several devices.
- With one device it was the same bit for bit (ADR 0021), and no longer
  is: a batch's size now follows the time its device measured, and a
  running mean rounds by how the passes were cut into batches.
- There is no mode that makes an image the same bit for bit: that would
  need batches of a fixed size and a static split of the passes, which
  ADR 0021 rejected.

### Whether a device paid off is measured, and said

- `BM_Render` renders a product on the CPU alone, the GPU alone and both
  over one `PassCounter`, and reports samples and rays per second, the
  devices' occupancy, their time waiting for work, and allocations. The
  GPU's utilization and memory bandwidth are measured with Nsight Systems
  and perf, not in code.
- A run ends with the `device-share` hint
  (docs/adr/0025-a-run-ends-with-measured-hints.md) when a device rendered
  too small a share of the passes to pay for itself, naming the
  `--devices` that leaves it out. umbra never leaves a device out on its
  own.

## Considered options

- **Keep ADR 0011's single-source stages and queues on every device.** One
  code, but a CPU would stream every stage's paths through main memory,
  and its tiles could not stay in its caches.
- **A megakernel on the CPU, one path at a time per thread.** It keeps a
  path in registers, but forms no batches for OSL, and leaves Embree's
  streams and the compiler's SIMD nothing to work on.
- **Two path tracers, each written for its device, sharing nothing.** The
  fastest on paper, but every feature twice, and the drift ADR 0011 feared.
- **Shares of the passes computed from each device's measured speed.** The
  pull of ADR 0021 already gives each device what it can render, and
  needs no model of a device that changes speed as it renders.
- **Splitting a pass's pixels between a CPU and a GPU.** A counter over two
  dimensions and overlapping films, for a gain no benchmark has shown;
  ADR 0021 rejected it. It comes back only with a benchmark.
- **A core reserved for each GPU's host thread.** A guess at a cost the
  blocking wait removes; the benchmarks will say if it is needed.
- **A configurable tile size or batch duration.** A user cannot know a good
  value (ADR 0040): they are measured and fixed.

## Consequences

- A feature's math is written once; its scheduling, on a CPU and on a GPU,
  may be written twice. #102 and #103 are rewritten to this decision.
- The CPU device's render state gains a buffer of paths per thread; the GPU
  device's gains the queues of a fixed capacity.
- Batches change size as a product renders: `BatchLog`'s trace and the
  frame's figures show each device's batches and their durations.
- The protocol gains `kPassesLost`. A cluster runs one build
  (docs/adr/0031-a-cluster-runs-one-build-of-umbra.md), and the protocol
  has no version (docs/adr/0057-the-protocol-has-no-version-of-its-own.md).
- A heterogeneous render is shown to be faster than its fastest device by a
  benchmark, not assumed; when it is not, the run says so.
