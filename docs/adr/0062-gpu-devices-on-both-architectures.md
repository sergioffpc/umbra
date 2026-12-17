# GPU devices on both architectures

This decision supersedes the section "Devices on arm64 are CPUs only" of
docs/adr/0029-linux-arm64-is-a-native-target.md. Under that section, CUDA is
not built for arm64, and `umbra devices` lists CPU devices only there.
Whether a machine has an NVIDIA GPU does not depend on its CPU. arm64 servers
and workstations with PCIe slots, such as Ampere Altra and AmpereOne, take
the same cards as amd64 ones. NVIDIA builds CUDA for them. Once umbra runs on
their Neoverse N1 cores (docs/adr/0060-linux-arm64-is-built-for-armv8-2-a.md),
the build is all that keeps their GPUs out. Everything else ADR 0029 decides
stands. This decision also revises
docs/adr/0060-linux-arm64-is-built-for-armv8-2-a.md, which left the devices
on arm64 as CPUs only.

## The GPU module does not depend on the CPU

- `UMBRA_GPU` means the same on amd64 and arm64:
  - `AUTO` builds the GPU module (`libumbra-gpu.so`) when nvcc and the OptiX
    headers are found;
  - `ON` fails only when they are missing;
  - `OFF` never builds it.

  No message of the build or of umbra names an architecture.
- At run time umbra finds NVIDIA GPUs on arm64 as on amd64. It finds them
  through the GPU module, the driver and the OptiX runtime of the host.
  `--devices=gpu0` means the same on both.
- Device code is `sm_120` SASS only on both, for the RTX 50 series
  (Blackwell). Grace Hopper (`sm_90`) and GB10 (`sm_121`) are left out until
  a host needs them.

## The images carry the same NVIDIA stack

- The toolchain image of each architecture carries the NVIDIA development
  stack under `/opt/cuda`. It holds the same CUDA components on both. They
  come from NVIDIA's redist archives: `linux-x86_64` on amd64, and
  `linux-sbsa`, the build for Arm servers, on arm64. Each component has one
  version on both and a SHA-256 per architecture. The OptiX headers are the
  same release on both.
- LLVM is built with the NVPTX backend on arm64 as on amd64, so that OSL
  compiles shaders for OptiX on both.
- The deps image builds the same GPU backends on both: OpenSubdiv's osdGPU,
  NanoVDB's CUDA headers, Open Image Denoise's CUDA device and OSL's OptiX
  support.
- The release image of each architecture carries the GPU module, with the
  CUDA runtime linked into it statically. The driver and the OptiX runtime
  come from the host, as before.

Apple silicon still has no GPU devices. macOS has no NVIDIA driver, and
Podman's virtual machine passes no GPU through. That now follows from the
hardware, not from the build. On a Mac, the GPU module is in the image and
finds no GPU, as on an amd64 machine without one.

## CI compiles the GPU module on both

The CI runners have no GPU on either architecture. On arm64, as on amd64, CI
builds the GPU module and audits the build tree. Nothing runs the module.

## Considered options

- **Keep arm64 CPU only.** It saves the arm64 images the NVIDIA stack and the
  NVPTX backend. It also leaves every arm64 host with a GPU unable to use it.
- **The GPU module on arm64, the dependencies without CUDA.** It saves the
  rebuild of LLVM and of the deps layer on arm64. But the GPU device's future
  shading, denoising, subdivision and volumes lean on those backends. Each of
  them would then differ between the architectures.
- **More GPU architectures** (`sm_90`, `sm_121`) for the Grace-based
  machines. No host umbra targets has one yet. Each architecture adds compile
  time and code size to every build.

## Consequences

- The arm64 toolchain layer is built again once, with NVPTX. The arm64 deps
  layer is built after it once, with CUDA.
- The arm64 toolchain and deps images grow by the NVIDIA stack, as the amd64
  ones did.
- The release image of arm64 grows by the GPU module.
- The GPU module's tests run on GPU hosts only, amd64 or arm64, and CI has
  neither.
- `docs/architecture.md`, the README, CONTRIBUTING, the Dockerfiles' comments
  and the device READMEs no longer say that arm64 has no GPU devices.
