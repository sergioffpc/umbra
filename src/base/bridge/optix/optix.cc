// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the bridge loads OptiX. Every call into OptiX's host API goes through a
// table of functions, which optixInit fills from the driver's OptiX runtime.
//
// 1. This file defines the table, once for the bridge.
// 2. Initialize calls optixInit once, in a function-local static. It turns the
//    result into a message that says what to fix.

#include "umbra/base/bridge/optix/optix.h"

#include <optix.h>
#include <optix_function_table.h>
#include <optix_function_table_definition.h>  // IWYU pragma: keep
#include <optix_stubs.h>
#include <optix_types.h>

#include <expected>
#include <format>
#include <string>

#include "umbra/base/bridge/optix/errors.h"

namespace umbra::base::bridge::optix {

Result<void> Initialize() {
  static const OptixResult kResult = optixInit();
  switch (kResult) {
    case OPTIX_SUCCESS:
      return {};
    case OPTIX_ERROR_LIBRARY_NOT_FOUND:
      return std::unexpected(std::string(
          "OptiX: the driver's OptiX runtime (libnvoptix.so.1) is missing; "
          "in a container, the GPU must come with the graphics libraries"));
    case OPTIX_ERROR_UNSUPPORTED_ABI_VERSION:
      return std::unexpected(std::format(
          "OptiX: the driver is too old for OptiX {}.{}.{} (ABI {})",
          OPTIX_VERSION / 10000, OPTIX_VERSION / 100 % 100, OPTIX_VERSION % 100,
          OPTIX_ABI_VERSION));
    default:
      return std::unexpected(std::format("OptiX: optixInit failed ({})",
                                         static_cast<int>(kResult)));
  }
}

}  // namespace umbra::base::bridge::optix
