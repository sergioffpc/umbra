# GPUs of vendors other than NVIDIA

umbra renders on CPUs, and on NVIDIA GPUs through CUDA and OptiX. umbra has
no GPU device for AMD, Intel or Apple GPUs. It has no backend over HIP and
HIPRT, SYCL, Vulkan ray tracing or Metal.

## Why this is out of scope

The GPU device is a module loaded at run time (`libumbra-gpu.so`), behind
the `Device` interface. In principle, a second module could sit beside it.
Most of that module, though, is OptiX: the pipeline and its programs, the
acceleration structures and the launch. Only the single-source code
compiles for both the CPU and CUDA. That code lives in the headers of the
rendering modules, such as camera rays, the film, the sampler and the
steps of a path. `include/umbra/base/core/single_source.h` defines how it is
marked. Each other vendor needs a backend of its own:

- **AMD**, through HIP and HIPRT. HIP is close to CUDA, so the
  single-source code ports. But HIPRT has no pipeline of programs like
  OptiX's. ROCm is a large dependency that supports few consumer GPUs.
- **Intel**, through SYCL and Embree's GPU path. That path reuses the
  Embree API that the CPU device uses. But it needs the DPC++ compiler
  beside umbra's LLVM toolchain.
- **All three**, through Vulkan ray tracing. One backend covers NVIDIA
  (RTX 20 and later), AMD (RDNA 2 and later) and Intel (Arc and Xe2) on
  Linux. But Vulkan shaders compile to SPIR-V. The code shared with the CPU
  is lost, unless another compiler (Slang) joins the toolchain. On NVIDIA,
  Vulkan tends to trail OptiX, so the OptiX backend stays beside it.
- **Apple**, through Metal. Vulkan ray tracing does not reach Apple GPUs:
  MoltenVK does not implement the ray tracing extensions. And umbra runs in
  Linux containers, which get no GPU from the VM on macOS (see
  docs/adr/0062-gpu-devices-on-both-architectures.md). A Metal backend runs
  outside the container, on macOS, a deployment umbra does not have.

Every backend also brings its own dependency stack into the images of both
architectures. Each backend needs hardware to be tested on, and CI has no
GPU at all. Each backend follows every change to the integrator, and lays
out its own wavefront over it. The cost is several times the GPU device's, for
vendors no user of umbra has asked for.

The module boundary and the single-source code keep the door open. Shading
written as single-source code, away from OptiX's API, ports with a new
backend. If this decision is revisited, the likely way in is HIP and HIPRT,
the nearest to CUDA.

## Prior requests

- #688: "Support GPUs of vendors other than NVIDIA" (decided during the
  triage of #687)
