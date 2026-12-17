# linux/arm64 is tuned to the Apple M1

This decision is superseded by
docs/adr/0060-linux-arm64-is-built-for-armv8-2-a.md. Under ADR 0060,
`linux/arm64` is built with `-march=armv8.2-a+fp16+dotprod+rcpc` and generic
tuning. So it also runs on the Neoverse N1 hosts that take an NVIDIA GPU.

This record carried the number 0057, which
docs/adr/0057-the-protocol-has-no-version-of-its-own.md took too. It is 0065
so that a number names one decision.

This decision revises docs/adr/0029-linux-arm64-is-a-native-target.md. Under
ADR 0029, `linux/arm64` is built with `-mcpu=apple-m2`, and the Apple M1 is
not supported. The use case of the arm64 image is the release image running
in Podman on a Mac with Apple silicon. The M1 is the first of those Macs. An
image that refuses the M1 refuses part of the machines it is made for.
Everything else ADR 0029 decides stands:

- native builds and tests, with no emulation;
- CPU devices only;
- the dependencies' arm64 paths;
- one multi-arch image.

## The baseline is the M1

- `linux/arm64` is built with `-mcpu=apple-m1`, for umbra and every
  dependency layer. The flag sets the ISA: Armv8.4-A with most of Armv8.5-A,
  and the extensions of the M1's cores. Those include
  FP16, FP16FML, DotProd, SHA3, SHA512, AES, RCPC, FRINT, FlagM2, SB and
  PAuth. The flag also sets the M1's scheduling model, as `-mtune` would.
- ISPC compiles Open Image Denoise's CPU kernels. ISPC gets
  `--cpu=apple-a14`, the M1's cores, since ISPC knows no `apple-m1`.

LLVM defines what `apple-m2` adds to `apple-m1`: BF16, I8MM, BTI, FGT, ECV,
AMUv1p1 and FPAC. Of these, only BF16 and I8MM add instructions that user
code runs. umbra's CPU devices do not need them. A library may have code for
them behind `__ARM_FEATURE_BF16` or `__ARM_FEATURE_MATMUL_INT8`. Such a
library compiles its other path. A library that selects them at run time
still selects them.

Apple M1 and later run the arm64 image, since M2, M3 and M4 have every
feature of the M1. Some servers are still not supported, and the CPU check
rejects them:

- AWS Graviton2 and Ampere Altra (Armv8.2-A);
- AWS Graviton3 (Neoverse V1, without FRINT).

AWS Graviton4 (Neoverse V2) runs the image.

## The CPU check follows

The CPU check of `umbra` checks every feature of `-mcpu=apple-m1` that the
compiler may emit in user code. ADR 0029 describes the same check for the M2.
BF16 and I8MM leave its list. BTI is not in `apple-m1`, so the check no
longer needs to leave it out.

## CI is unchanged

The arm64 runners of GitHub Actions (Neoverse N2) have every user feature of
the M1. So CI keeps running the arm64 tests there. The runners still have
SVE, which the M1 lacks, as the M2 did. So the deps workflow keeps failing a
library of the arm64 image that uses SVE outside the functions it selects at
run time.

## Considered options

- **Keep the M2.** It keeps BF16, I8MM and the M2's tuning. umbra's CPU
  devices do not use them: their SIMD is Embree's and OpenQMC's NEON, and OSL
  shades one point at a time on arm64. And the M2 refuses every M1 Mac.
- **`-march=armv8.4-a` with generic tuning.** It accepts about the same
  machines as `-mcpu=apple-m1`. But it gives up the Armv8.5-A extensions the
  M1 has, and the M1's tuning. Tuning to the oldest core the image is made
  for costs little on the later ones, which share its microarchitecture.

## Consequences

- The arm64 dependency layer is built again once, cold, with the new flag.
- A binary tuned to the M1 runs on the M2 and later, tuned less well there.
- These name the M1: the README's platform, the platform row and the release
  diagram of `docs/architecture.md`, `CONTRIBUTING.md` and the CPU check's
  messages.
