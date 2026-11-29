// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Sets the calling thread's FTZ and DAZ bits. Subnormal numbers, their cost
// and why a renderer flushes them: see include/umbra/core/floating_point.h.
//
// 1. Set MXCSR's flush-to-zero bit (bit 15, FZ) through the SSE intrinsic.
// 2. Set its denormals-are-zero bit (bit 6, DAZ) through the SSE3 one; each
//    macro reads MXCSR, changes its bit and writes it back, so the rounding
//    mode and exception masks stay as they were.

#include "umbra/core/floating_point.h"

#include <pmmintrin.h>
#include <xmmintrin.h>

namespace umbra::core {

void ConfigureThreadFloatingPoint() {
  _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
  _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);
}

}  // namespace umbra::core
