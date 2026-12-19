// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The floating-point state that every umbra thread renders with. Subnormal
// numbers are flushed to zero. Then no arithmetic on the CPU pays for them,
// and every thread rounds tiny values the same way.
//
// A subnormal number is a float smaller than the smallest normal float. An
// IEEE 754 binary32 float has a sign s, an 8-bit exponent field e and a
// 23-bit fraction f. It is normal when 1 ≤ e ≤ 254, with this value:
//
//   (−1)ˢ · 1.f · 2⁽ᵉ⁻¹²⁷⁾
//
// The smallest normal float is 2⁻¹²⁶ ≈ 1.18 · 10⁻³⁸. With e = 0 and f ≠ 0
// the float is subnormal, also called denormal, with this value:
//
//   (−1)ˢ · 0.f · 2⁻¹²⁶
//
// Subnormals reach down to 2⁻¹⁴⁹ ≈ 1.4 · 10⁻⁴⁵. They fill the gap between
// the smallest normal and zero evenly. That is gradual underflow. It keeps
// x − y = 0 exactly when x = y. Below 2⁻¹²⁶ a float loses one bit of
// precision per halving.
//
// Subnormals are slow on many x86 cores. An SSE or AVX operation with a
// subnormal input or result leaves the fast path. A microcode assist then
// costs about a hundred cycles, against a few for normal operands.
//
// A path tracer meets such values in ordinary scenes:
//
// - A path's throughput is a product of one factor per bounce, often well
//   below one. The factor is f · cos θ / p. f is the BSDF in 1/sr
//   (include/umbra/render/frontend/delegate/material.h). θ is the angle between
//   the sampled direction and the surface normal. p is that direction's PDF in
//   1/sr (include/umbra/render/backend/sampler/sampler.h).
// - The tails of exponentials sink toward zero. One is a microfacet
//   distribution far from its peak. Another is the transmittance exp(−σt)
//   of a path through a medium. σ is the extinction coefficient in 1/m, and
//   t is the distance in m.
//
// A value below 2⁻¹²⁶ adds nothing a pixel can show. Radiance in a pixel
// is of order one, and its float32 spacing is 2⁻²³. Radiance is the flux a
// ray carries per unit projected area and solid angle, in W/(m²·sr)
// (include/umbra/render/frontend/delegate/light.h). Yet a few subnormals in a
// hot loop can slow a whole batch many times over.
//
// So umbra sets two bits of the thread's MXCSR register. MXCSR controls the
// thread's SSE and AVX arithmetic:
//
// - Flush-to-zero (FTZ) makes a subnormal result zero of the same sign.
// - Denormals-are-zero (DAZ) reads a subnormal input as zero.
//
// Neither bit changes any normal value. A GPU's arithmetic does not read
// this register. nvcc fixes the GPU's subnormal handling when it compiles.
//
// On arm64 the thread's FPCR register controls its floating-point and NEON
// arithmetic. One bit of it, FZ, does what FTZ and DAZ do together. FZ
// makes subnormal inputs and results of single and double precision zero.
// Arm cores mostly handle subnormals at full speed, so FZ costs nothing
// there either. umbra sets FZ so that both targets round tiny values the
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

#pragma once

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::thread {

// Configures the floating-point state of the calling thread. Subnormal
// results flush to zero (FTZ), and subnormal inputs read as zero (DAZ). On
// arm64 the FZ bit does both. Subnormal handling is then the same on every
// thread, and costs nothing.
//
// ConfigureThread (thread_setup.h) calls it first on every umbra thread.
// The state lives in the thread's own register. A thread that a library
// starts, such as a oneTBB pool thread, may start without it. The call is
// cheap: two read-modify-writes of MXCSR, or one of FPCR. Calling it again
// is harmless.
void ConfigureThreadFloatingPoint();

}  // namespace umbra::base::thread

UMBRA_ASSUME_NONNULL_END
