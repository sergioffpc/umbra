// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Conversions from the CUDA driver's types to the CUDA runtime's. CUDA has two
// interfaces, the driver's and the runtime's, and each has a type of its own
// for an address on a GPU. The driver's is CUdeviceptr, an integer. The
// runtime's is a pointer. OptiX takes the driver's, so the GPU module holds
// addresses that way, and converts one when it calls the runtime. Part of the
// CUDA bridge (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).

#pragma once

#include <cuda.h>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::cuda {

// The pointer the CUDA runtime takes for `address` on the GPU. It holds the
// same bits. The memory is the GPU's, so code on the CPU must never read or
// write through the pointer. Null for 0.
[[nodiscard]] void* PointerOf(CUdeviceptr address);

}  // namespace umbra::base::bridge::cuda

UMBRA_ASSUME_NONNULL_END
