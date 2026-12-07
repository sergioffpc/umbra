// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the CUDA bridge converts the driver's addresses to the runtime's
// pointers.
//
// 1. A CUdeviceptr and a pointer have the same size on the 64-bit hosts
//    umbra runs on, so the conversion copies the bits.

#include "umbra/ext/cuda/conversions.h"

#include <cuda.h>

#include <bit>

namespace umbra::ext::cuda {

void* PointerOf(CUdeviceptr address) { return std::bit_cast<void*>(address); }

}  // namespace umbra::ext::cuda
