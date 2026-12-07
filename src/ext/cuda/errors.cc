// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the CUDA bridge words the runtime's errors and holds its log.
//
// 1. Check formats a message only when the runtime failed, from `what`,
//    the runtime's description of the error and its name.
// 2. The log hook is a function-local static, set by SetLog.

#include "umbra/ext/cuda/errors.h"

#include <cuda_runtime_api.h>
#include <driver_types.h>

#include <expected>
#include <format>

#include "log.h"
#include "umbra/core/lazy_format.h"
#include "umbra/core/log.h"
#include "umbra/core/log_hook.h"
#include "umbra/core/safety.h"

namespace umbra::ext::cuda {

Result<void> Check(cudaError_t error, const core::LazyFormat& what) {
  if (error == cudaSuccess) {
    return {};
  }
  return std::unexpected(std::format("CUDA: {}: {} ({})", what.Format(),
                                     cudaGetErrorString(error),
                                     cudaGetErrorName(error)));
}

core::LogHook& Logging() {
  static core::LogHook hook;
  return hook;
}

void SetLog(core::LogFunction UMBRA_NULLABLE log, core::LogLevel threshold) {
  Logging().Set(log, threshold);
}

}  // namespace umbra::ext::cuda
