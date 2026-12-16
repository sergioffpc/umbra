# linux/arm64 is built for Armv8.2-A

This decision leaves the devices on arm64 as CPUs only. That part is
superseded by docs/adr/0062-gpu-devices-on-both-architectures.md, under
which the GPU module is built on arm64 as on amd64.

This decision supersedes
docs/adr/0065-linux-arm64-is-tuned-to-the-apple-m1.md. Under that ADR,
`linux/arm64` is built with `-mcpu=apple-m1`. It needs the features of
Armv8.4-A and most of Armv8.5-A.

Some arm64 hosts take an NVIDIA GPU: servers with PCIe slots, such as
Ampere Altra and AWS Graviton2. They have Neoverse N1 cores, which are
Armv8.2-A, and the CPU check refuses them. Building the GPU module on arm64
(#687) is worth nothing while umbra does not start on those hosts.

Everything else ADR 0029 decides about arm64 stands:

- native builds and tests, no emulation;
- CPU devices only;
- the dependencies' arm64 paths;
- one multi-arch image.

## The baseline is Armv8.2-A with the Neoverse N1's extensions

- **The flags.** `linux/arm64` is built with
  `-march=armv8.2-a+fp16+dotprod+rcpc`: umbra and every dependency layer.
  - Armv8.2-A includes LSE, RDM, CRC32 and DPB.
  - The N1 adds the half-precision arithmetic, the dot products and the
    release-consistent loads.
  - `-march` without `-mcpu` schedules for a generic Armv8 core, as
    `-mtune=generic` would.
- **The cryptographic extensions stay out.** They are optional in
  Armv8.2-A, and umbra does not use them. The libraries that do (libsodium,
  FFmpeg) select them at run time.
- **ISPC gets `--cpu=cortex-a78`.** ISPC compiles Open Image Denoise's CPU
  kernels, and it knows no Neoverse. The Cortex-A78 is the core with the
  N1's features: Armv8.2-A, FP16, DotProd, RCPC, and AES and SHA2, which
  the kernels do not use.
- **`UMBRA_ARCH` stays the cache variable that holds the target.** It is
  now given to `-march` on both architectures. The CPU check knows only the
  default on each, as before. Another value builds only with the check's
  list of features changed to match it.

The image runs on these CPUs, and every one has the features of the
baseline:

- the Apple M1 and later;
- Ampere Altra and AmpereOne;
- AWS Graviton2 and later;
- NVIDIA Grace;
- Azure Cobalt 100, the CI runners.

## The CPU check follows

The CPU check of `umbra` checks every feature of the baseline that the
compiler may emit in user code. These are FP, ASIMD, CRC32, LSE, RDM, FP16,
ASIMDHP, DotProd, DPB and RCPC, as the Linux HWCAPs report them. A CPU
without one of them stops with a fatal error that names what is missing.

## The M1's tuning costs little

On an Apple M1 host, the benchmarks of `python3 -m forge bench` ran two
ways: with `-mcpu=apple-m1` and with the new baseline. umbra's own code was
built each way, against the same dependency layer. That layer was the one
built with `-mcpu=apple-m1`. The pull request of #687 has the table.

No hot case lost more than the noise of its runs. umbra's hot loops are
three:

- Embree's traversal, in the dependency layer;
- OpenQMC's NEON, in the dependency layer;
- scalar shading, which gains nothing from the Armv8.3-A to 8.5-A
  extensions.

## Considered options

- **Keep `-mcpu=apple-m1`.** It keeps the M1's tuning and the extensions of
  Armv8.3-A to 8.5-A, which umbra's hot loops do not use. It refuses every
  Neoverse N1 host: the arm64 servers that take a GPU.
- **`-mcpu=neoverse-n1`.** It gives the same features plus the crypto
  extensions. But it is tuned to the N1, which is not the core most arm64
  users run. Generic tuning favors none.
- **`-march=armv8-a`, with function multiversioning on the hot paths.** It
  reaches every arm64 core. But umbra's SIMD is in the dependencies, which
  would all lose FP16 and DotProd. And no host umbra targets lacks
  Armv8.2-A.

## Consequences

- The arm64 dependency layer is built again, cold, with the new flags,
  once.
- Apple silicon runs a binary tuned to no core in particular, within the
  noise of the M1's tuning.
- These name the baseline instead of the M1:
  - the README's platform;
  - the platform row and the release diagram of `docs/architecture.md`;
  - `CONTRIBUTING.md`;
  - the CPU check's messages.
- The arm64 image still has no GPU module. Building it is the second half
  of #687, with its own ADR revising ADR 0029's devices on arm64.
