# gpu

The GPU device, `umbra::device::gpu`, renders on an NVIDIA GPU. It is the
counterpart of the CPU device: it renders the same light, and shares the sample
passes of each image with the other devices. It implements the `Device`
interface of `umbra::device::pipeline`, which never depends on it.

It comes in two parts:

- **The loader** is linked into the umbra binary.
- **The GPU module**, `libumbra-gpu.so`, holds all the code that needs CUDA and
  OptiX, NVIDIA's libraries for running code and for tracing rays on a GPU. The
  loader opens it as umbra runs, when it is installed. On a machine without it,
  umbra has no GPU devices.

## Words

| Word | What it is | Explained in |
|---|---|---|
| Host | The program on the CPU, which gives the GPU its work | `include/umbra/base/bridge/cuda/runtime.h` |
| Stream | The queue of the work that the host gives the GPU | `include/umbra/base/bridge/cuda/runtime.h` |
| Kernel, launch | A function that many GPU threads run at once, and the request to run it | `backend/pipeline.h` |
| Pipeline | The programs that trace rays, compiled together with OptiX's own code | `backend/pipeline.h` |
| GAS, IAS | The trees of boxes that a ray walks: one per piece of geometry, and one over all their instances | `backend/pipeline.h` |
| Shader binding table | The table that says which programs run for what a ray meets | `backend/pipeline.h` |
| Motion transform | What places an instance that moves while the shutter is open | `backend/instances.h` |
| Warp divergence | The time that GPU threads lose when they do different things | `backend/paths.h` |
| Path queue | The list of the paths that wait for one step of the path tracer | `backend/paths.h` |
| Wave | The paths that go through the steps together, up to 2²⁰ | `backend/paths.h` |

## From a scene to an image

1. **Load.** The loader opens the module, checks that it is of the same build,
   and asks it which GPUs there are.
2. **Commit.** For every frame, the host hands the device what changed in the
   scene. The device copies it into the GPU's memory, and builds the GASes and
   the IAS from it (`backend/device.h`).
3. **Take a zone.** The device's host thread takes a zone, a run of image tiles,
   with every sample pass left of them, from the counter that all devices
   share. A pass is one sample of every pixel (`zone_steps.h`).
4. **Queue a step.** The host renders the zone's passes in steps of 16. It
   splits a step into waves, and queues seven kinds of launch for each: start
   the wave, make the camera rays, trace them, shade what they met, trace the
   shadow rays, finish the last paths, and gather the samples into the film.
   The three in the middle run once per bounce (`backend/render.h`).
5. **Follow the paths.** On the GPU, each launch takes its paths from the queue
   that the launch before it filled (`backend/paths.h`). Each path finds its
   pixel in the zone's image tiles (`backend/zone_pixels.h`).
6. **Wait, and go on.** The host thread sleeps until the step is done, then
   queues the next one, or takes the next zone. After the last zone, the module
   copies the film into the host's memory.

## The loader

Public headers (`include/umbra/device/gpu/`):

- `module.h`: the loader.
  - `Module` loads the module with `dlopen`, and calls it. It looks for the
    module in `lib/`, next to the `bin/` directory of the executable.
  - `DescribeGpus` gives what `umbra devices` lists.
  - `CreateDevice` makes the `pipeline::Device` of a GPU, `gpu<ordinal>`. The
    device commits and renders through the module.
  - The device's host thread takes zones of at most `kGpuZoneImageTiles` image
    tiles, and renders each in steps of `kStepPasses` passes. A step of a whole
    zone fills one wave of paths. The host waits once per step, and records the
    render into the device's `BatchLog`.
  - The module copies the film into host memory once after the last zone. It
    also copies the film after a step when a `CopyRequest` asks, and sets it to
    zero after a hand-over takes it.
- `module_abi.h`: the table of functions that the module exports through its
  one C symbol, `umbra_gpu_module`.
  - The table carries an ABI version: a hash of `module_abi.h` and of every
    header of umbra's that it includes. The build computes the hash
    (`cmake/UmbraModuleAbi.cmake`) into `module_abi_version.h`, from the
    template `module_abi_version.h.in`. The loader refuses a module whose
    version is not its own.
  - The loader hands the module umbra's log function through the table. The
    module's messages then show as the `gpu` component's.
  - Through the table, the module describes every GPU, usable or not. It
    creates and destroys a device on a GPU, and commits a change set to it. It
    hands the device a frame's guiding field. It prepares the render of a
    product, renders a step of a zone, traces a batch of a learning phase, and
    copies or clears its film. It gives the figures of a device's last
    commit, and the GPU's live figures.
  - The change set crosses as the view of plain data that
    `umbra/contract/prim/change_set.h` describes. The module reads it only
    during the call. So does the guiding field, as the view of
    `umbra/render/backend/guiding/guiding_field.h`. The figures cross as the
    plain `CommitFigures` of `umbra/contract/metric/commit_figures.h`, into the
    loader's memory. The light samples of a learning phase cross into a span of
    the loader's memory, which the loader sizes for every sample of the batch.
  - A call's status is a message and an outcome. The outcome tells out of
    memory (`kOutOfMemory`, as the CUDA and OptiX bridges word it) from other
    failures. The loader turns out of memory into `kResourceExhausted`.
  - `DescribeGpus` adds what the loader reads from sysfs: each GPU's NUMA node
    and the kernel driver's version.
  - A GPU's `ComputeCapability`, the driver's `CudaVersion` and the module's
    `OptixVersion` cross as the numbers CUDA and OptiX encode. Each type's
    formatter writes the release: "sm_120", "13.4", "9.1.0".

`zone_steps.h`, beside the loader, holds the loop of zones and steps. It runs
on the device's host thread, and calls the module once per step. So its tests
run without a GPU.

## The module

`backend/` is the module itself, built with `UMBRA_GPU` (see
`cmake/UmbraCuda.cmake`). clang compiles its host code. nvcc compiles its device
code (`.cu`) to PTX, an assembly language for GPUs, which is embedded into the
module. The driver's OptiX compiles the PTX for the GPU at hand before a device
first renders, unless its disk cache holds the result (see [Compiling the
programs](#compiling-the-programs)). The module describes the GPUs, and which of them are usable:
`sm_120` or newer, with a driver whose OptiX the module can use.

| File in `backend/` | What it holds |
|---|---|
| `module.cc` | The functions of the table |
| `device.h` | A device: its stream, its OptiX context, all that it holds, and its commit |
| `prototype.h` | A prototype: its arrays, its GAS, and its updates |
| `light.h`, `light_record.h` | Lights and cameras, and a light's parameters as a program reads them |
| `held.h`, `instances.h`, `rows.h` | Primvars and placements, the records of the IAS, and OptiX's layout of a transform |
| `accel.h` | The build of a GAS or an IAS |
| `estimate.cc` | The estimate of a frame's memory, without a commit |
| `pipeline.h` | The OptiX pipeline and its shader binding table |
| `paths.h` | The paths, their queues and the stages |
| `launch.h` | The parameters that every launch of a step reads |
| `field.h` | The device's copy of the guiding field |
| `learning.h` | The records that the paths of a learning phase keep |
| `wavefront.cu` | The programs that run on the GPU |
| `optix_values.cuh` | How the programs carry points, vectors and transforms into OptiX and back |
| `triangle_surface.cuh` | Where a ray that leaves a triangle starts, as the OptiX Toolkit bounds the hardware's rounding |
| `learning_records.cuh` | What the stages of a learning render do to keep their light samples |
| `render.h` | The render of a product: the launches of a step, and the device film |
| `zone_pixels.h` | The table of the image tiles, and the pixel at each place of a zone |
| `nvml.h` | The GPU's live figures: its memory, its load and its slowdown |
| `accounts.h` | What the bytes of the GPU's memory are for |
| `support.h` | The module's log and errors |

The host code calls the CUDA runtime and OptiX only through their bridges,
`umbra::base::bridge::cuda` and `umbra::base::bridge::optix`. The CUDA runtime
is linked statically (`cudart_static`). The module links the bridges, and hands
them its log function. The programs call OptiX's device intrinsics directly
(`docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md`).

### What a device holds

Each device that the module creates has its own stream and OptiX context. The
module makes the GPU's context with `cudaDeviceScheduleBlockingSync`. So the
device's host thread sleeps while it waits for a step, and leaves its core to
the CPU devices
(`docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md`). Each
call makes the device's GPU current on the calling thread, so every device
commits on a host thread of its own.

The device holds what the commits gave it in the GPU's memory, by id, in the id
tables of `umbra/device/memory/id_table.h`:

- the arrays of each prototype: points as `float3` at a 16-byte stride, one
  array per motion key;
- the parameters and placements of each light and camera;
- the acceleration structures built from them.

Of each material, a device holds its base color
(`umbra/render/backend/material/base_color.h`). Of each texture, it holds only
the id. It applies the ids as every device does. So a texture id that does not
apply fails the GPU device's commit as it fails a CPU device's.

### Compiling the programs

OptiX compiles the module's PTX into code for the GPU and its driver. It takes
seconds, so a device does it once, before the render node joins the run, and
not as its first frame renders:

1. The render node opens the stage, then asks each device to compile its
   programs (`ModuleDevice::CompilePrograms`, through the ABI's
   `compile_programs`). The device makes its pipeline and its path arrays.
2. OptiX looks for each compiled program in its disk cache, by a key of the
   PTX, the options, the GPU and the driver. The cache is the directory that
   `OPTIX_CACHE_PATH` names. OptiX's log says whether each lookup found the
   program (include/umbra/base/bridge/optix/owners.h), and the device reads
   the last one: a hit means the programs came from the cache.
3. A device that compiled says how long it took. The render node adds up its
   devices' times and sends the sum in its kReady, so the coordinator node
   reports it, apart from every frame. While the devices compile, its
   heartbeats say since when, so the coordinator node shows the compile as it
   lasts.

A device whose compile fails renders nothing until its first render tries
again, and fails there: it then sits out the frame, as any GPU that fails.

### Acceleration structures

- One GAS per prototype. A prototype that deforms within the shutter has one
  motion key per motion sample. New triangles (`kTopology`) rebuild the GAS. New
  points alone (`kPoints`) refit it, as `PlanAccelUpdate` decides. New points
  rebuild it instead the first time, when its number of motion keys or of points
  changes, and after `kMaxRefits` refits in a row. A GAS is built with
  `OPTIX_BUILD_FLAG_ALLOW_UPDATE` only once its points have changed, so static
  geometry never pays for it.
- One GAS per light with a shape (sphere, rect, disk, cylinder). It is a single
  custom primitive that bounds the shape in light space. `BoundsOf` of
  `umbra/render/backend/light/light_shapes.h` gives every device the bounds.
  The device builds the GAS whenever the light is committed.
- One IAS, rebuilt at every commit. It has a record per instance of each
  prototype and of each light with a shape, which points to its GAS. An
  instance that moves within the shutter sits behind an
  `OptixMatrixMotionTransform`.

Motion keys span the shutter as times 0 to 1. The pipeline traces graphs of any
kind, with motion blur, up to three levels deep.

### What a commit counts

- The bytes the device's CUDA memory holds, and those it uploaded. The CUDA
  bridge keeps these counts for each GPU as its buffers are allocated, freed and
  written.
- The bytes it holds by kind. Each buffer names its kind as it is allocated, and
  the bridge counts it under an account of that kind (`backend/accounts.h`). So
  the kinds sum to the bytes held.
- The GASes built and refitted, which each build counts into the device's tally.
- The GASes kept.
- The IAS's instances and time.

The commit logs each GAS built, refitted or rebuilt, and the IAS, at trace
level.

### What a frame would take

A device estimates what a frame would take of the GPU's memory without a
commit (`ModuleDevice::EstimateMemory`, through the ABI's `estimate_memory`;
`include/umbra/device/pipeline/memory_estimate.h`). It allocates and uploads
nothing. Each buffer that a commit uploads has the size of an array of the
change set, and OptiX gives the size of each GAS and of the IAS from the counts
of their inputs, without a build (`optixAccelComputeMemoryUsage`). So the
estimate is known to the byte, all but the running sums of the emitters'
powers, which are there only when some light emits. The file that uploads each
buffer gives its bytes too, beside the upload. The temporary memory of a build
is freed once the build is done, and is left out.

### The path tracer

A device renders the path tracer of `umbra/render/backend/integrator` as a
wavefront
(`docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md`):

- The paths live in arrays of a fixed capacity, `kPathCapacity`, 2²⁰ paths. The
  arrays take `kPathBytes` per path, 276 bytes, so 276 MiB in all. They are
  allocated as the device compiles its programs, and kept for every product.
- A step's samples are numbered pass after pass, over the pixels of its zone. A
  wave takes as many of them as the paths hold: whole passes when a pass fits,
  or a part of one pass (`WaveSamples`). A zone of 256 image tiles has 65,536
  pixels, so a step of its 16 passes is one wave of 2²⁰ paths.
- Each stage is a ray generation program, launched on the device's stream. A
  stage takes only the paths still going, from a queue that the stage before
  filled. The queues' lengths stay in the GPU's memory, so the host never reads
  them.
- The shading calls the integrator's `ShadeVertex`: it adds the light of a point
  that the path drew on a light, once the shadow ray finds nothing in the way,
  and draws the direction the path goes on. A path that meets a light adds its
  `EmitterLight`; one that leaves the scene adds the `EscapedLight` of the
  infinite lights. A guided bounce reads its region of the guiding field as a
  `StreamedRegion`, which keeps nothing per lobe in the thread's local memory
  (`include/umbra/render/backend/guiding/streamed_region.h`).
- The gathering sums each pixel's samples of the wave in one thread, and takes
  their mean into the film's running mean, as
  `umbra/render/backend/pixel/accumulation.h` does on every device. The count
  plane of the film says how many samples each pixel's mean holds, so the zones
  of one film may hold different passes. A wave holds each pixel the same
  number of times, so no two threads update a pixel at once. The host waits
  once per step, for its last wave.
- A closest-hit program for triangles writes what the path met: the point's
  distance, the point, its normal, where the rays that leave it start, and the
  triangle's index. NVIDIA's OptiX Toolkit finds the point and the starts. It
  bounds the rounding of the hardware's triangle test, which grows with the
  triangle's size (`include/umbra/base/math/reach.h`,
  `docs/adr/0091-nvidias-libraries-are-used-where-they-exist.md`). The shading
  finds the base color of the triangle's material by the prototype's id and the
  triangle's index.
- An intersection program and a closest-hit program for the lights' shapes meet
  each light's exact shape, as `light_shapes.h` defines it. The starts of the
  rays that leave a light's shape follow from the point's reach, as on a CPU
  device.
- A shadow ray stops at the first thing it meets, and runs no closest-hit
  program.

Each light's emitters come from the single-source `AddEmitters` at the light's
upload. A commit joins them, in the order of the lights' ids, into one table
that the device holds (`AppendEmitters`). The scene's bounding sphere, which a
distant light and the dome need, comes from the IAS's bounds, which its build
emits. Each record of a light's instance in the IAS names the emitter of that
instance, so a path that meets a light's shape finds its emitter.

### Path guiding

A device that holds a guiding field draws its bounces as a CPU device does
(`umbra/render/backend/integrator/guided_bsdf.h`):

- `Device::Guide` copies the field's arrays into the GPU's memory, and then a
  `GuidingField` whose views point at those copies (`backend/field.h`). Every
  launch's parameters hold its address, and the shading reads it with the
  single-source reader of `src/render/backend/guiding`. The field counts under
  its own kind of memory, `kGuiding`, and the next commit drops it.
- `Device::Learn` traces the passes of a learning phase's small image
  (`backend/learning.h`). Each path keeps a record of each of its first
  `kMostSampledBounces` bounces, in the GPU's memory. The gathering turns the
  records into light samples with the rules and the math that the CPU devices
  share (`umbra/render/backend/integrator/light_samples.h`), and the host
  copies them out once the batch is done, into an array that the device keeps
  from one call to the next. The output has room for every sample that the
  paths may keep, and the gathering asserts it. The CPU trains the field from
  them.
- A device that cannot copy the field fails its `Guide`, and the render stops,
  as for a learning phase that fails.

A GPU device writes the color, depth, normal and albedo that the CPU devices
write. A CPU device and a GPU device draw the same samples and call the same
math, so their images agree within noise. The tests of
`tests/device/gpu/module_test.cc` compare them.

The module makes each product's camera model on the host, from the device's copy
of the camera. It uses the camera code of `src/render/backend/camera`, which it
builds in. Before its first render, a device compiles the pipeline. It uploads
the sampler's cache and the spectral tables. Its film, in its memory, grows to
the largest product it renders, as does the table of its image tiles, which the
host numbers in the product's image tile order. The film code of `src/contract/film`, also built in,
plans the film's layout on the host. The layout travels in each launch's
parameters.

### Building the CUDA sources

CUDA sources are compiled with a workaround for Imath's intrinsics
(`cmake/UmbraCuda.cmake`):

- The single-source code calls Imath, under `umbra::base::math`. Imath's
  `half.h` includes `<x86intrin.h>` in nvcc's host pass, or `<immintrin.h>` with
  F16C. The host pass compiles a `.cu` file's host code with clang.
- clang 23's intrinsic headers call builtins that nvcc's front end does not
  know.
- So every CUDA source predefines the headers' include guards,
  `__X86INTRIN_H` and `__IMMINTRIN_H`. It is compiled with `-mno-f16c`, so that
  `half.h` converts without intrinsics. The C++ targets keep their intrinsics.
- On arm64, the module is built as on amd64
  (`docs/adr/0062-gpu-devices-on-both-architectures.md`). There `half.h`
  includes no intrinsic header, and the workaround is not applied.

The workaround is needed while nvcc's front end does not read the intrinsic
headers of its clang, and Imath includes them outside the device pass.
