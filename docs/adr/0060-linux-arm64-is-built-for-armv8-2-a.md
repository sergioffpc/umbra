# linux/arm64 is built for Armv8.2-A

The devices on arm64 that this decision leaves as CPUs only are superseded by
docs/adr/0062-gpu-devices-on-both-architectures.md, under which the GPU
module is built on arm64 as on amd64.

This decision supersedes
docs/adr/0057-linux-arm64-is-tuned-to-the-apple-m1.md, under which
`linux/arm64` is built with `-mcpu=apple-m1` and needs the features of
Armv8.4-A and most of Armv8.5-A. The arm64 hosts that take an NVIDIA GPU,
servers with PCIe slots such as Ampere Altra and AWS Graviton2, have
Neoverse N1 cores, Armv8.2-A, and the CPU check refuses them. Building the
GPU module on arm64 (#687) is worth nothing while umbra does not start on
those hosts. Everything else ADR 0029 decides about arm64 stands: native
builds and tests, no emulation, CPU devices only, the dependencies' arm64
paths and one multi-arch image.

## The baseline is Armv8.2-A with the Neoverse N1's extensions

- `linux/arm64` is built with `-march=armv8.2-a+fp16+dotprod+rcpc`, umbra
  and every dependency layer: Armv8.2-A, which includes LSE, RDM, CRC32
  and DPB, with the half-precision arithmetic, the dot products and the
  release-consistent loads that the N1 adds. `-march` without `-mcpu`
  schedules for a generic Armv8 core, as `-mtune=generic` would.
- The cryptographic extensions stay out: they are optional in Armv8.2-A,
  umbra does not use them, and the libraries that do (libsodium, FFmpeg)
  select them at run time.
- ISPC, which compiles Open Image Denoise's CPU kernels and knows no
  Neoverse, gets `--cpu=cortex-a78`, the core with the N1's features
  (Armv8.2-A, FP16, DotProd, RCPC, and AES and SHA2, which the kernels do
  not use).
- `UMBRA_ARCH` stays the cache variable that holds the target, now given to
  `-march` on both architectures. The CPU check knows only the default on
  each, as before: another value builds only with the check's list of
  features changed to match it.

The image runs on the Apple M1 and later, Ampere Altra and AmpereOne, AWS
Graviton2 and later, NVIDIA Grace, and Azure Cobalt 100, the CI runners.
Every one of them has the features of the baseline.

## The CPU check follows

The CPU check of `umbra` checks every feature of the baseline that the
compiler may emit in user code: FP, ASIMD, CRC32, LSE, RDM, FP16, ASIMDHP,
DotProd, DPB and RCPC, as the Linux HWCAPs report them. A CPU without one of
them stops with a fatal error that names what is missing.

## The M1's tuning costs little

On an Apple M1 host, the benchmarks of `python3 -m forge bench` ran with
`-mcpu=apple-m1` and with the new baseline, umbra's own code built each way
against the same dependency layer, the one built with `-mcpu=apple-m1` (the
pull request of #687 has the table). No hot case lost more than the noise
of its runs. umbra's hot loops are Embree's traversal and OpenQMC's NEON,
both in the dependency layer, and scalar shading, which gains nothing from
the Armv8.3-A to 8.5-A extensions.

## Considered options

- **Keep `-mcpu=apple-m1`.** It keeps the M1's tuning and the extensions of
  Armv8.3-A to 8.5-A, which umbra's hot loops do not use, and refuses every
  Neoverse N1 host, the arm64 servers that take a GPU.
- **`-mcpu=neoverse-n1`.** The same features plus the crypto extensions, but
  tuned to the N1, which is not the core most arm64 users run: generic
  tuning favours none.
- **`-march=armv8-a`, with function multiversioning on the hot paths.** It
  reaches every arm64 core, but umbra's SIMD is in the dependencies, which
  would all lose FP16 and DotProd, and no host umbra targets lacks
  Armv8.2-A.

## Consequences

- The arm64 dependency layer is built again, cold, with the new flags, once.
- Apple silicon runs a binary tuned to no core in particular, within the
  noise of the M1's tuning.
- The README's platform, the platform row and the release diagram of
  `docs/architecture.md`, `CONTRIBUTING.md` and the CPU check's messages
  name the baseline instead of the M1.
- The arm64 image still has no GPU module. Building it is the second half
  of #687, with its own ADR revising ADR 0029's devices on arm64.
