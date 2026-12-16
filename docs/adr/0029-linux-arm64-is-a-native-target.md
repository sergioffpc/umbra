# linux/arm64 is a native target, tuned to the Apple M2

This decision is revised by
docs/adr/0065-linux-arm64-is-tuned-to-the-apple-m1.md. Under ADR 0065,
`linux/arm64` is built with `-mcpu=apple-m1`, and the Apple M1 is
supported. Its baseline is revised in turn by
docs/adr/0060-linux-arm64-is-built-for-armv8-2-a.md. Under ADR 0060,
`linux/arm64` is built with `-march=armv8.2-a+fp16+dotprod+rcpc` and generic
tuning.

Its section "Devices on arm64 are CPUs only" is superseded by
docs/adr/0062-gpu-devices-on-both-architectures.md. Under ADR 0062, the GPU
module, the NVIDIA stack of the images and the GPU backends of the
dependencies are built on arm64 as on amd64.

This decision revises docs/adr/0005-releases-are-a-chiseled-image.md, under
which the release image is `linux/amd64` only. umbra gains a second target,
`linux/arm64`, built and tested natively beside `linux/amd64`. The use case
is the release image running in Podman on a Mac with Apple silicon,
natively, without Rosetta. Everything else ADR 0005 decides stands: one
chiseled image, its contract, and how it is signed and attested.

This decision was revised for the penumbra image (#635). An image that
compiles nothing may build its arm64 image under QEMU. The penumbra image is
one: it installs a Python wheel and its pinned dependencies. Emulation
costs such an image little and tests nothing of the hardware. The section
"No emulation" holds for every image that compiles, and for CI.

## Two targets, each with one baseline

- `linux/amd64` stays at `x86-64-v3` (AVX2, FMA, BMI2), as before.
- `linux/arm64` is built with `-mcpu=apple-m2`. The flag sets two things.
  It sets the ISA: Armv8.6-A with the extensions of the M2's cores (FP16,
  FP16FML, DotProd, BF16, I8MM, SHA3, SHA512, AES, RCPC, FRINT, BTI, PAuth
  among them). It sets the M2's scheduling model, as `-mtune` would. A
  binary tuned to the M2 runs correctly on any core that has those
  features. It is only tuned less well there.

Apple M2 and later run the arm64 image: M3 and M4 have every feature of the
M2. These CPUs are not supported, and the CPU check rejects them:

- Apple M1 (Armv8.4-A with most of Armv8.5-A, without BF16 and I8MM);
- AWS Graviton2 and Ampere Altra (Armv8.2-A);
- AWS Graviton3 (Neoverse V1, Armv8.4-A, without FRINT).

The check leaves out BTI. Its landing pads are hints, which run as no-ops
on a core without it. AWS Graviton4 (Neoverse V2) has the features and runs
the image.

The other baselines that were weighed are under **Considered options**.

## CI tests on the arm64 runners of GitHub Actions

The arm64 hosted runners of GitHub Actions (the `ubuntu-*-arm` images) run
on Azure Cobalt 100. Its cores are Arm Neoverse N2 (Armv9.0-A). The N2 has
the user features of Armv8.6-A that the M2 adds to Armv8.5-A, BF16 and
I8MM. It also has DotProd, FP16 and FP16FML. So CI runs umbra's tests there
on the binary tuned to the M2.

The crypto extensions (AES, SHA2, SHA3, SHA512) are optional in the N2.
LLVM does not assume them for `-mcpu=neoverse-n2`. This is the one
assumption about the runners that the hardware's name does not settle. The
CPU check (below) runs before every test. So a runner without one of them
fails the first arm64 test instead of passing unseen.

## No emulation

Each architecture is built natively on a runner of its own. Neither the
images nor the CI use QEMU or Rosetta.

## Devices on arm64 are CPUs only

CUDA is not built for arm64. Podman on macOS gives its Linux virtual
machine no NVIDIA GPU, and Metal does not reach a Linux container. On
arm64, `umbra devices` lists CPU devices only. There `--devices=gpu0` is a
usage error that says the build has no GPU devices on arm64. The devices of
docs/adr/0004-render-devices.md are otherwise unchanged.

## The dependencies take their arm64 paths

The dependencies keep their x86-64 paths on amd64 and take these on arm64:

- **Embree** uses its NEON path, through sse2neon and avx2neon.
- **OSL** shades one point at a time, with no batched shading. Its batched
  shading is built only for x86-64 ISAs.
- **OpenQMC** uses its NEON path.
- **Imath** uses its scalar path. Its only SIMD, the F16C conversions of
  `half`, is x86-64's.
- **OpenVDB** is built without VCL.
- **The denoiser** uses Open Image Denoise's CPU device, whose kernels ISPC
  compiles for aarch64.

## The CPU check knows both baselines

On arm64, the CPU check of `umbra` runs from `.preinit_array` as on amd64.
It reads the features of the CPU from the kernel's `AT_HWCAP` and
`AT_HWCAP2`, through `getauxval`. It checks every feature of
`-mcpu=apple-m2` that the compiler may emit in user code. Some features of
Armv8.6-A are used only by the kernel, such as FGT and AMU. They have no
HWCAP bit and are not checked. A CPU without one of the checked features
stops with a fatal error that names the missing features. It does not stop
with an illegal instruction.

## The release is one multi-arch image

`ghcr.io/sergioffpc/umbra:X.Y.Z`, with its tags `X.Y`, `X` and `latest`,
becomes a manifest list of the two platform images, amd64 and arm64.
`podman run` and `docker run` pull the one that matches the machine.
Each platform image is signed with cosign and carries its own SLSA build
provenance and SBOM, as ADR 0005 describes. The index is signed and attested
as well.

## Considered options

- **`-march=armv8.2-a`**, the baseline of the M1, Graviton2 and Altra. It
  reaches the most machines but gives up BF16, I8MM and the M2's tuning.
  The machines it would add are not the use case. `armv8-a`, and every
  baseline between `armv8.2-a` and Armv8.6-A, trade the same way. Each
  earlier one reaches more machines and loses more of the M2.
- **`-march=armv8.6-a` with generic tuning.** It accepts the same machines
  as `-mcpu=apple-m2`, minus the extensions the M2 has beyond Armv8.6-A. It
  schedules for no core in particular. Tuning to the one core the image is
  made for costs nothing on the others that matter.

- **Rosetta.** Podman on macOS can run the amd64 image through Rosetta for
  Linux. Translation costs throughput in a program that spends its time in
  SIMD loops. Its support for the AVX2 and FMA instructions of `x86-64-v3`
  depends on the macOS version. A renderer that is slow on its
  main laptop target, or refuses to start, is not a target.
- **arm64 images built under QEMU** on amd64 runners. Emulation is about an
  order of magnitude slower than a native build. The dependency build
  (LLVM, OpenUSD, OSL) would no longer fit the time limit of a job. Tests
  run under emulation would also test QEMU's translation more than the
  hardware.
- **A separate tag for arm64**, such as `X.Y.Z-arm64`. Every user would have
  to choose the tag for their machine, and scripts would differ between
  machines. A manifest list chooses for them.

## Consequences

- CI time grows. The toolchain and dependency images are built twice, once
  per architecture, and every change to a submodule rebuilds the
  dependencies on both. The hosted arm64 runners have 4 vCPUs. So a cold
  build of the dependencies on arm64 takes hours. It must fit the time
  limit of the deps workflow's jobs, as the amd64 build does. A build that
  does not fit resumes from its cache on the next run.
- Both build caches double. The ccache of the dependency build, kept in an
  image on GHCR, holds one cache per architecture. The toolchain's build
  tree is kept in the GitHub Actions cache. It holds one tree per
  architecture within the same size limit, so its entries are evicted
  sooner.
- Every test runs on both architectures. A test that relies on x86-64
  behavior, such as an instruction set or the rounding of an intrinsic,
  must hold on both, or say why it does not.
- The README's platform, the platform row of `docs/architecture.md` and the
  CPU check's messages change when the arm64 build lands, not before.
- A feature that needs a GPU is not available on arm64. Renders there use
  the CPU devices. The denoiser runs on the CPU. The arm64 release image
  carries no GPU module.
- The prebuilt tools of the deps image
  (docs/adr/0018-prebuilt-tools-of-the-deps-image.md) are taken per
  architecture, each archive pinned by its own SHA-256.
