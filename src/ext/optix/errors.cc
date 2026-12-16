// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the OptiX bridge words OptiX's errors and holds its log.
//
// 1. Check formats a message only when OptiX fails. The message holds
//    `what`, OptiX's description of the result, and the result's name.
// 2. IsOutOfMemory looks in a message for the name that Check gives
//    OPTIX_ERROR_HOST_OUT_OF_MEMORY. That name is the enumerator's own.
// 3. The log hook is a function-local static, which SetLog sets.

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
  // optixGetErrorName returns the enumerator's name. This test does not call
  // it, because it goes through OptiX's function table. The table is null
  // until OptiX loads.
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
