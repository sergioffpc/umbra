# device/gpu

The GPU device, `umbra::device::gpu`, kept out of the umbra binary: umbra
links only the loader, and the backend is a separate module,
`libumbra-gpu.so`, loaded at run time when it is installed and a usable GPU
exists. It implements the `Device` interface of `umbra::device`, which never
depends on it.

Public headers (`include/umbra/device/gpu/`):

- `module.h`: the loader. `Module` loads the module with `dlopen` and calls
  it; `DescribeGpus` is what `umbra devices` lists, and `CreateDevice` makes
  the `device::Device` of a GPU, `gpu<ordinal>`, which commits and renders
  through the module. Its host thread takes a product's sample passes from
  the counter in batches of `kPassesPerLaunch`, has the module render each
  batch in one launch over the whole data window and waits for it before it
  takes the next, so each batch is recorded on the host, into the device's
  `BatchLog` when it records, then has the module copy the film into host
  memory: once after the last batch, and after a batch when a `CopyRequest`
  asks. The module is looked up in `lib/` next to the `bin/` directory of
  the executable.
- `module_abi.h`: the table of functions the module exports through its one
  C symbol, `umbra_gpu_module`, with its ABI version, a hash of
  `module_abi.h` and of every header of umbra's it includes that the build
  computes (`cmake/UmbraModuleAbi.cmake`) into `module_abi_version.h`, from
  the template `module_abi_version.h.in`; the loader refuses a module whose
  version is not its own. The loader hands the module umbra's log function
  through it, so the module logs as the `gpu` component without logging
  state of its own, and the module describes every GPU through it, usable or
  not. It also creates and destroys a device on a GPU, commits a change set
  to it, prepares the render of a product and renders a batch of its passes
  and copies its film to the host, and hands back the figures of a device's
  last commit: the change set crosses as the view of plain data that
  `umbra/device/change_set.h` describes, read only during the call, and the
  figures as the plain `CommitFigures` of `umbra/device/commit_figures.h`,
  into the loader's memory. A call's status is a message, and an outcome
  that tells out of memory (`kOutOfMemory`, as the CUDA and OptiX bridges
  word it) from other failures, which the loader turns into
  `kResourceExhausted`. `DescribeGpus` adds what the loader reads from
  sysfs: each GPU's NUMA node and the kernel driver's version.

`backend/` is the module itself, built with `UMBRA_GPU` (see
`cmake/UmbraCuda.cmake`): host code compiled by clang, and device code
(`.cu`) compiled by nvcc to PTX and embedded into the module, which the
driver's OptiX compiles when a device first renders. It describes the GPUs
and which of them are usable (`sm_120` or newer, with a driver whose OptiX
it can use).

The host code calls the CUDA runtime (linked statically, `cudart_static`)
and OptiX only through their bridges, `umbra::ext::cuda` and
`umbra::ext::optix`, which the module links and hands its log function.
The programs call OptiX's device intrinsics directly
(`docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md`).

The single-source code calls Imath, under `umbra::math`, whose `half.h`
includes `<x86intrin.h>` (or `<immintrin.h>` with F16C) in nvcc's host
pass, the pass that compiles a `.cu` file's host code with clang. clang 23's
intrinsic headers call builtins that nvcc's front end does not know, so
every CUDA source predefines their include guards, `__X86INTRIN_H` and
`__IMMINTRIN_H`, and is compiled with `-mno-f16c`, so that `half.h` takes
its conversions without intrinsics (`cmake/UmbraCuda.cmake`). The C++
targets keep their intrinsics. On arm64, where the module is built as on
amd64 (`docs/adr/0062-gpu-devices-on-both-architectures.md`), `half.h`
includes no intrinsic header, and the workaround is not applied. The
workaround can go once nvcc's front end reads the intrinsic headers of the
clang it is given, or Imath stops including them outside the device pass.

Each device the module creates has its own stream and OptiX context, and
holds in the GPU's memory, by id, in the id tables of
`umbra/device/id_table.h`, what the commits gave it: the arrays of
each prototype (points as `float3` at a 16-byte stride, one array per motion
key), the parameters and placements of each light and camera, and the
acceleration structures built from them:

- one GAS per prototype, with one motion key per motion sample when it
  deforms within the shutter. `kTopology` rebuilds it; `kPoints` refits it,
  and rebuilds it when its number of motion keys or of points changes and
  after `kMaxRefits` refits in a row, as `PlanAccelUpdate` decides. It is
  built with `OPTIX_BUILD_FLAG_ALLOW_UPDATE` only once its points have
  changed, so that static geometry never pays for it;
- one GAS per light with a shape (sphere, rect, disk, cylinder): a single
  custom primitive that bounds the shape in the light's own space, as
  `BoundsOf` of `umbra/light/light_shapes.h` gives it to every device, built
  whenever the light is committed;
- one IAS, rebuilt at every commit, with a record per instance of each
  prototype and of each light with a shape, which points to its GAS: an
  instance that moves within the shutter sits behind an
  `OptixMatrixMotionTransform`.

A commit counts its figures as it goes: the bytes the device's CUDA memory
holds and those it uploaded, from the counts the CUDA bridge keeps for each
GPU as its buffers are allocated, freed and written; the GASes built and
refitted, which each build counts into the device's tally; the GASes kept;
and the IAS's instances and time. It logs each GAS built, refitted or
rebuilt, and the IAS, at trace.

Motion keys span the shutter as times 0 to 1. Each call makes the device's
GPU current on the calling thread, so that every device commits on a host
thread of its own. Of each material, a device holds its base color
(`umbra/material/base_color.h`), and of each texture its id alone, applied as
every device applies the ids, so that a texture id that does not apply
fails its commit as it fails a CPU device's.

A device renders with the placeholder integrator's OptiX pipeline
(`placeholder.cu`): a ray generation program that runs the single-source
placeholder pixel of `umbra/integrator/placeholder.h` and the film's
accumulation of `umbra/film/accumulation.h`, with the camera model, pixel
filter, sampler and spectral tables, one thread per pixel of the data window,
which
draws the batch's samples of its pixel and takes their mean into the film's
running mean; a closest-hit program for triangles, which finds the base
color of the triangle's material by the prototype's id and the triangle's
index; and an intersection and a closest-hit program for the lights' shapes,
which read each light's shape and color by its id. It traces graphs of any
kind, with motion blur, up to three levels deep. It writes the color, depth,
normal and albedo the CPU devices write. The module makes each product's
camera model on the host, from the device's copy of the camera, with the
camera code of `src/device`, which it builds in. At its first render a
device compiles the pipeline and uploads the sampler's cache and the spectral
tables; its film, in its memory, grows to the largest product it renders. The
film's layout,
planned on the host with the film code of `src/device`, which the module
also builds in, travels in each launch's parameters.
