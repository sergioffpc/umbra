// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Sets the calling thread's flush-to-zero state.
// include/umbra/base/thread/floating_point.h explains subnormal numbers, their
// cost and why a renderer flushes them.
//
// On amd64:
//
// 1. Set MXCSR's flush-to-zero bit (bit 15, FZ) through the SSE intrinsic.
// 2. Set MXCSR's denormals-are-zero bit (bit 6, DAZ) through the SSE3
//    intrinsic.
//
// Each macro reads MXCSR, changes its bit and writes MXCSR back. The
// rounding mode and the exception masks stay as they were.
//
// On arm64:
//
// 1. Read FPCR through the ACLE's system register intrinsic.
// 2. Set FPCR's flush-to-zero bit (bit 24, FZ). FZ flushes the subnormal
//    inputs and results of both single and double precision.
// 3. Write FPCR back. The rounding mode and the other controls stay as they
//    were.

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

// Is FPCR's bit 24, FZ. On arm64 it alone does what MXCSR's FTZ and DAZ do
// together, for both inputs and results.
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
