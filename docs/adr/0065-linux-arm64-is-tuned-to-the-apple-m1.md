# linux/arm64 is tuned to the Apple M1

This decision is superseded by
docs/adr/0060-linux-arm64-is-built-for-armv8-2-a.md: `linux/arm64` is
built with `-march=armv8.2-a+fp16+dotprod+rcpc` and generic tuning, so
that it also runs on the Neoverse N1 hosts that take an NVIDIA GPU.

This record carried the number 0057, which
docs/adr/0057-the-protocol-has-no-version-of-its-own.md took too; it is
0065 so that a number names one decision.

This decision revises docs/adr/0029-linux-arm64-is-a-native-target.md, under
which `linux/arm64` is built with `-mcpu=apple-m2` and the Apple M1 is not
supported. The use case of the arm64 image is the release image running in
Podman on a Mac with Apple silicon, and the M1 is the first of those Macs:
an image that refuses it refuses part of the machines it is made for.
Everything else ADR 0029 decides stands: native builds and tests, no
emulation, CPU devices only, the dependencies' arm64 paths and one
multi-arch image.

## The baseline is the M1

- `linux/arm64` is built with `-mcpu=apple-m1`, umbra and every dependency
  layer. The flag sets the ISA, Armv8.4-A with most of Armv8.5-A and the
  extensions of the M1's cores (FP16, FP16FML, DotProd, SHA3, SHA512, AES,
  RCPC, FRINT, FlagM2, SB, PAuth among them), and the M1's scheduling model,
  as `-mtune` would.
- ISPC, which compiles Open Image Denoise's CPU kernels, gets
  `--cpu=apple-a14`, the M1's cores: ISPC knows no `apple-m1`.

What `apple-m2` adds to `apple-m1`, as LLVM defines them, is BF16, I8MM,
BTI, FGT, ECV, AMUv1p1 and FPAC. Of these only BF16 and I8MM add
instructions user code runs. umbra's CPU devices do not need them; a
library with code for them behind `__ARM_FEATURE_BF16` or
`__ARM_FEATURE_MATMUL_INT8` compiles its other path, and one that selects
them at run time still does.

Apple M1 and later run the arm64 image: M2, M3 and M4 have every feature
of the M1. AWS Graviton2 and Ampere Altra (Armv8.2-A) and AWS Graviton3
(Neoverse V1, without FRINT) are still not supported, and the CPU check
rejects them. AWS Graviton4 (Neoverse V2) runs it.

## The CPU check follows

The CPU check of `umbra` checks every feature of `-mcpu=apple-m1` that the
compiler may emit in user code, as ADR 0029 describes for the M2. BF16 and
I8MM leave its list. BTI is not in `apple-m1`, so the check no longer needs
to leave it out.

## CI is unchanged

The arm64 runners of GitHub Actions (Neoverse N2) have every user feature
of the M1, so CI keeps running the arm64 tests there. They still have SVE,
which the M1 lacks as the M2 did, so the deps workflow keeps failing a
library of the arm64 image that uses SVE outside the functions it selects
at run time.

## Considered options

- **Keep the M2.** It keeps BF16, I8MM and the M2's tuning, which umbra's
  CPU devices do not use: its SIMD is Embree's and OpenQMC's NEON, and OSL
  shades one point at a time on arm64. It refuses every M1 Mac.
- **`-march=armv8.4-a` with generic tuning.** It accepts about the same
  machines as `-mcpu=apple-m1` while giving up the Armv8.5-A extensions the
  M1 has and its tuning. Tuning to the oldest core the image is made for
  costs little on the later ones, which share its microarchitecture.

## Consequences

- The arm64 dependency layer is built again, cold, with the new flag, once.
- A binary tuned to the M1 runs on the M2 and later, tuned less well there.
- The README's platform, the platform row and the release diagram of
  `docs/architecture.md`, `CONTRIBUTING.md` and the CPU check's messages
  name the M1.
