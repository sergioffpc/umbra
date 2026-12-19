// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Conversions from the CUDA driver's types to the CUDA runtime's. OptiX
// takes the driver's types. The GPU module holds an address on a GPU as the
// driver's CUdeviceptr, an integer, and hands the runtime a pointer. Part of
// the CUDA bridge (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).

#pragma once

#include <cuda.h>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::cuda {

// The pointer the CUDA runtime takes for `address` on the GPU. It holds the
// same bits, and the host must never dereference it. Null for 0.
[[nodiscard]] void* PointerOf(CUdeviceptr address);

}  // namespace umbra::base::bridge::cuda

UMBRA_ASSUME_NONNULL_END
