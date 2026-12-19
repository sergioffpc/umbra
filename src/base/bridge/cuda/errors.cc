// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the CUDA bridge words the runtime's errors and holds its log.
//
// 1. Check formats a message only when the runtime fails. The message
//    holds `what`, the runtime's description of the error, and the error's
//    name.
// 2. IsOutOfMemory looks in a message for the name that Check gives
//    cudaErrorMemoryAllocation.
// 3. The log hook is a function-local static, which SetLog sets.

#include "umbra/base/bridge/cuda/errors.h"

#include <cuda_runtime_api.h>
#include <driver_types.h>

#include <expected>
#include <format>
#include <string_view>

#include "log.h"
#include "umbra/base/core/lazy_format.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/log_hook.h"

namespace umbra::base::bridge::cuda {

Result<void> Check(cudaError_t error, const core::LazyFormat& what) {
  if (error == cudaSuccess) {
    return {};
  }
  return std::unexpected(std::format("CUDA: {}: {} ({})", what.Format(),
                                     cudaGetErrorString(error),
                                     cudaGetErrorName(error)));
}

bool IsOutOfMemory(std::string_view message) {
  return message.contains(
      std::format("({})", cudaGetErrorName(cudaErrorMemoryAllocation)));
}

diagnostic::LogHook& Logging() {
  static diagnostic::LogHook hook;
  return hook;
}

void SetLog(diagnostic::LogFunction UMBRA_NULLABLE log,
            diagnostic::LogLevel threshold) {
  Logging().Set(log, threshold);
}

}  // namespace umbra::base::bridge::cuda
