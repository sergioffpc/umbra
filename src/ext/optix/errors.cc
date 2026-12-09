// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the OptiX bridge words OptiX's errors and holds its log.
//
// 1. Check formats a message only when OptiX failed, from `what`, OptiX's
//    description of the result and its name.
// 2. IsOutOfMemory looks in a message for the name Check gives
//    OPTIX_ERROR_HOST_OUT_OF_MEMORY, its enumerator.
// 3. The log hook is a function-local static, set by SetLog.

#include "umbra/ext/optix/errors.h"

#include <optix_host.h>
#include <optix_stubs.h>
#include <optix_types.h>

#include <expected>
#include <format>
#include <string_view>

#include "log.h"
#include "umbra/core/lazy_format.h"
#include "umbra/core/log.h"
#include "umbra/core/log_hook.h"
#include "umbra/core/safety.h"

namespace umbra::ext::optix {

Result<void> Check(OptixResult result, const core::LazyFormat& what) {
  if (result == OPTIX_SUCCESS) {
    return {};
  }
  return std::unexpected(std::format("OptiX: {}: {} ({})", what.Format(),
                                     optixGetErrorString(result),
                                     optixGetErrorName(result)));
}

bool IsOutOfMemory(std::string_view message) {
  // optixGetErrorName gives an error's enumerator; it is not called here,
  // since it goes through OptiX's function table, null until OptiX loads.
  return message.contains("(OPTIX_ERROR_HOST_OUT_OF_MEMORY)");
}

core::LogHook& Logging() {
  static core::LogHook hook;
  return hook;
}

void SetLog(core::LogFunction UMBRA_NULLABLE log, core::LogLevel threshold) {
  Logging().Set(log, threshold);
}

}  // namespace umbra::ext::optix
