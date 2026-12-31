// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Makes the calling thread flush subnormal numbers to zero.
// include/umbra/base/thread/floating_point.h explains what those numbers are,
// what they cost and why a renderer flushes them.
//
// The mode is one or two bits of a register that also holds other settings,
// such as how the thread rounds. So the code reads the register, sets its bits
// and writes the register back. The other settings stay as they were.
//
// On x86-64, the register is MXCSR. Each intrinsic reads and writes it:
//
// 1. Set the flush-to-zero bit (bit 15, FZ), for results.
// 2. Set the denormals-are-zero bit (bit 6, DAZ), for inputs.
//
// On arm64, the register is FPCR:
//
// 1. Read it.
// 2. Set the flush-to-zero bit (bit 24, FZ). It covers the inputs and results
//    of both single and double precision.
// 3. Write it back.

#include "umbra/base/thread/floating_point.h"

#ifdef __x86_64__
#include <pmmintrin.h>
#include <xmmintrin.h>
#elifdef __aarch64__
#include <arm_acle.h>

#include <cstdint>
#endif

namespace umbra::base::thread {

#ifdef __aarch64__
namespace {

// FPCR's bit 24, FZ. It alone does what FTZ and DAZ of MXCSR do together, for
// both inputs and results.
constexpr std::uint64_t kFpcrFlushToZero = std::uint64_t{1} << 24U;

}  // namespace
#endif

void ConfigureThreadFloatingPoint() {
#ifdef __x86_64__
  _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
  _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);
#elifdef __aarch64__
  __arm_wsr64("fpcr", __arm_rsr64("fpcr") | kFpcrFlushToZero);
#else
#error "umbra targets x86-64 and aarch64 only"
#endif
}

}  // namespace umbra::base::thread
