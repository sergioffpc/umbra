# GPUs of vendors other than NVIDIA

umbra renders on CPUs and on NVIDIA GPUs, through CUDA and OptiX. It has no
GPU device for AMD, Intel or Apple GPUs, and no backend over HIP and HIPRT,
SYCL, Vulkan ray tracing or Metal.

## Why this is out of scope

The GPU device is a module loaded at run time (`libumbra-gpu.so`) behind the
`Device` interface. In principle a second module could sit beside it. Most
of that module, though, is OptiX: the pipeline and its programs, the
acceleration structures and the launch. Only the code in
`include/umbra/device/single_source.h` (camera rays, the film, the
placeholder pixel) compiles for both the CPU and CUDA. Each other vendor
would need a backend of its own:

- **AMD**, through HIP and HIPRT. HIP is close to CUDA, so the single-source
  code ports, but HIPRT has no pipeline of programs like OptiX's, and ROCm is
  a large dependency that supports few consumer GPUs.
- **Intel**, through SYCL and Embree's GPU path. That reuses the Embree API
  the CPU device already uses, but it needs the DPC++ compiler beside
  umbra's LLVM toolchain.
- **All three**, through Vulkan ray tracing. One backend covers NVIDIA
  (RTX 20 and later), AMD (RDNA 2 and later) and Intel (Arc and Xe2) on
  Linux. But its shaders compile to SPIR-V, so the code shared with the CPU
  is lost unless yet another compiler (Slang) joins the toolchain. On NVIDIA
  it tends to trail OptiX, so the OptiX backend would stay beside it.
- **Apple**, through Metal. Vulkan ray tracing does not reach it: MoltenVK
  does not implement the ray tracing extensions. And umbra runs in Linux
  containers, which on macOS get no GPU from the VM (see
  docs/adr/0062-gpu-devices-on-both-architectures.md). A Metal backend would
  run outside the container, on macOS, a deployment umbra does not have.

Every backend also brings its own dependency stack into the images of both
architectures. Each needs hardware to be tested on, and CI has no GPU at
all. Each would have to follow every change to the integrator, which on the
GPU is still a placeholder. The cost is several times the current GPU device,
for vendors no user of umbra has asked for.

What keeps the door open is the module boundary and the single-source
code: shading written in `single_source.h`, away from OptiX's API, would
port with a backend if this decision is revisited. The way in, then, would
most likely be HIP and HIPRT, the nearest to CUDA.

## Prior requests

- #688: "Support GPUs of vendors other than NVIDIA" (decided during the
  triage of #687)
