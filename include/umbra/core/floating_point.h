// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The floating-point state every umbra thread renders with: subnormal
// numbers flushed to zero, so that no arithmetic on the CPU pays for them
// and every thread rounds tiny values the same way.
//
// An IEEE 754 binary32 float with sign s, 8-bit exponent field e and 23-bit
// fraction f is normal when 1 ≤ e ≤ 254, with value (−1)ˢ · 1.f · 2⁽ᵉ⁻¹²⁷⁾,
// the smallest being 2^−126 ≈ 1.18 · 10^−38. With e = 0 and f ≠ 0 it is
// subnormal (denormal), with value (−1)ˢ · 0.f · 2⁻¹²⁶, down to
// 2^−149 ≈ 1.4 · 10^−45: the subnormals fill the gap between the smallest
// normal and zero evenly, which is gradual underflow, and keep x − y = 0
// exactly when x = y. Below 2^−126 they lose one bit of precision per halving.
//
// On many x86 cores an SSE or AVX operation whose input or result is
// subnormal leaves the fast path for a microcode assist that costs on the
// order of a hundred cycles, against a few for normal operands. A path tracer
// meets such values in ordinary scenes. A path's throughput is a product of
// one factor f · cos θ / p per bounce, often well below one, with f the BSDF
// in 1/sr (see src/delegate/material.h), θ the angle between the sampled
// direction and the surface normal, and p that direction's PDF in 1/sr (see
// include/umbra/device/sampler.h). The tails of exponentials sink towards
// zero too: a microfacet distribution far from its peak, or the
// transmittance exp(−σt) of a path through a medium, with σ the extinction
// coefficient in 1/m and t the distance in m. (umbra's integrator is a
// placeholder; every thread flushes subnormals all the same.) A value
// below 2^−126 contributes nothing a pixel can show next to radiance (the flux
// a ray carries per unit projected area and solid angle, in W/(m²·sr); see
// src/delegate/light.h) of order one, whose float32 spacing is 2^−23, yet a few
// of them in a hot loop can slow a whole batch many times over.
//
// So umbra sets two bits of the thread's MXCSR register, which controls its
// SSE and AVX arithmetic: flush-to-zero (FTZ) makes a subnormal result zero
// of the same sign, and denormals-are-zero (DAZ) reads a subnormal input as
// zero. Neither changes any normal value. A GPU's arithmetic does not read
// this register: nvcc fixes its subnormal handling when it compiles.
//
// On arm64 the thread's FPCR register controls its floating-point and NEON
// arithmetic, and one bit of it, FZ, does what FTZ and DAZ do together:
// subnormal inputs and results of single and double precision become zero.
// Arm cores mostly handle subnormals at full speed, so the bit costs nothing
// there either; umbra sets it so that both targets round tiny values the
// same way.
//
// Sources:
// - IEEE, "IEEE Standard for Floating-Point Arithmetic", IEEE Std 754-2019;
//   the binary32 format and subnormal numbers.
// - Intel, "Intel 64 and IA-32 Architectures Software Developer's Manual",
//   Vol. 1; section 10.2.3, the MXCSR register and its FZ and DAZ flags.
// - Arm, "Arm Architecture Reference Manual for A-profile architecture",
//   DDI 0487; the FPCR register and its FZ bit, and flushing denormalized
//   numbers to zero.
// - David Goldberg, "What Every Computer Scientist Should Know About
//   Floating-Point Arithmetic", ACM Computing Surveys 23(1), 1991,
//   doi:10.1145/103162.103163; gradual underflow.

#ifndef UMBRA_CORE_FLOATING_POINT_H_
#define UMBRA_CORE_FLOATING_POINT_H_

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core {

// Configures the floating-point state of the calling thread: subnormal
// results flush to zero (FTZ) and subnormal inputs read as zero (DAZ), FZ on
// arm64, so subnormal handling is the same on every thread and costs
// nothing.
//
// Call it first on every thread that computes, tests and benchmarks
// included: the state is the thread's own register, and a thread started by
// a library (a oneTBB worker, say) is not guaranteed to start with it set.
// Cheap: two read-modify-writes of MXCSR, one of FPCR; calling it again is
// harmless.
void ConfigureThreadFloatingPoint();

}  // namespace umbra::core

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CORE_FLOATING_POINT_H_
