// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The mode in which every umbra thread computes with fractional numbers. In
// this mode, a number too close to zero to matter becomes zero. This file owns
// what a floating-point number is, what a subnormal number is, and why umbra
// flushes subnormals to zero.
//
// Floating-point numbers. A computer has to fit any number, huge or tiny, into
// a few bits. A float has 32. It keeps the first digits of the number, and
// where the point goes, as scientific notation does with 6.02 · 10²³. It works
// in base 2, and splits its bits in three:
//
// - 1 bit for the sign;
// - 8 bits for the exponent: which power of 2 to multiply by;
// - 23 bits for the fraction: the digits after the point. The digit before the
//   point is always 1, so it takes no bit.
//
// For example, 6 is 1.5 · 2². The exponent says 2, and the fraction says 0.5.
//
// The count of digits is fixed, so the gap from one float to the next is not.
// Each time the numbers double, the gap doubles too. From 1 to 2 the floats lie
// 2⁻²³ ≈ 0.00000012 apart. Just above a million, they lie 0.0625 apart. The
// drawing shows a tiny format with 2 bits of fraction, whose smallest power of
// 2 is ½. Each ┼ is a number it holds:
//
//   ├───────┼─┼─┼─┼─┼───┼───┼───┼───┼───────┼───────┼───────┼───────┤
//   0       ½       1               2                               4
//
// Subnormal numbers. The drawing has a hole between 0 and ½. The exponent has
// run out of smaller powers of 2, so with a 1 before the point there is
// nothing below ½. A result that falls in the hole would have to become 0 or ½.
//
// Subnormal numbers fill the hole. When the exponent has its smallest value,
// the digit before the point is 0 instead of 1. The numbers go on down to 0,
// with the same gap as just above ½:
//
//   ├─┼─┼─┼─┼─┼─┼─┼─┼───┼───┼───┼───┼───────┼───────┼───────┼───────┤
//   0       ½       1               2                               4
//     └─┬─┘
//   subnormal
//
// For example, ¾ − ⅝ = ⅛ lies in the hole. As a subnormal, it is still a number
// other than 0. So two different numbers never have a difference of 0. Closer
// to zero, a subnormal has fewer digits left: it loses one bit of precision
// each time it halves.
//
// In a float, the hole lies below 2⁻¹²⁶ ≈ 1.18 · 10⁻³⁸, and subnormals reach
// down to 2⁻¹⁴⁹ ≈ 1.4 · 10⁻⁴⁵. They are also called denormal numbers.
//
// The problem. Many x86 cores have fast circuits only for normal numbers. When
// an operation reads or gives a subnormal, the core hands it to a slow routine
// of its own. That takes about a hundred cycles, against a few for other
// numbers.
//
// A renderer that follows light from surface to surface, a path tracer, meets
// such numbers in ordinary scenes:
//
// - Long products. Each surface that the light meets lets through a share of
//   it, often well below one. The product of the shares is the path's
//   throughput (include/umbra/render/backend/integrator/path_throughput.h).
//   After ten surfaces that each let through a ten-thousandth, 10⁻⁴⁰ is left.
// - Exponentials. Some formulas fall toward zero very fast, such as the light
//   that gets through a thickness of fog, or the edge of a blurred highlight.
//   For example, e⁻⁹⁰ is about 8 · 10⁻⁴⁰.
//
// Such numbers add nothing that a pixel can show. The light in a pixel is a
// number of about 1, where a float cannot even tell apart two values closer
// than about 10⁻⁷. Yet a few subnormals in code that runs billions of times can
// make it many times slower.
//
// The solution. umbra tells the processor to treat every subnormal as zero.
// This is flushing to zero. No normal number changes. The cost is the property
// above: two different numbers very close to zero may now have a difference
// of 0.
//
// The mode is held in a register of the processor, and each thread has its own
// copy of it. On x86-64 the register is MXCSR, which controls the SSE and AVX
// arithmetic, and two of its bits set the mode:
//
// - Flush-to-zero (FTZ) turns a subnormal result into zero of the same sign.
// - Denormals-are-zero (DAZ) reads a subnormal input as zero.
//
// On arm64 the register is FPCR, which controls the floating-point and NEON
// arithmetic. One bit of it, FZ, does what FTZ and DAZ do together, in single
// and double precision. Arm cores mostly handle subnormals at full speed, so
// there FZ gains no time, and costs none. umbra sets it so that both kinds of
// processor round tiny numbers the same way.
//
// A GPU reads neither register. nvcc settles how a GPU treats subnormals when
// it compiles the code.
//
// Sources:
// - IEEE, "IEEE Standard for Floating-Point Arithmetic", IEEE Std 754-2019;
//   the binary32 format and subnormal numbers.
// - David Goldberg, "What Every Computer Scientist Should Know About
//   Floating-Point Arithmetic", ACM Computing Surveys 23(1), 1991,
//   doi:10.1145/103162.103163; how subnormals fill the hole above zero, which
//   he calls gradual underflow.
// - Intel, "Intel 64 and IA-32 Architectures Software Developer's Manual",
//   Vol. 1; section 10.2.3, the MXCSR register and its FZ and DAZ flags.
// - Arm, "Arm Architecture Reference Manual for A-profile architecture",
//   DDI 0487; the FPCR register and its FZ bit, and flushing denormalized
//   numbers to zero.

#pragma once

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::thread {

// Makes the calling thread flush subnormal numbers to zero, both the results
// of its arithmetic and the inputs. The other threads stay as they are.
//
// ConfigureThread (thread_setup.h) calls it first on every umbra thread. A
// thread that a library starts, such as a oneTBB pool thread, may start
// without the mode. The call is cheap: it reads and writes MXCSR twice, or FPCR
// once. Calling it again is harmless.
void ConfigureThreadFloatingPoint();

}  // namespace umbra::base::thread

UMBRA_ASSUME_NONNULL_END
