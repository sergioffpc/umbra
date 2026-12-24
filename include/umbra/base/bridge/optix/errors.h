// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// OptiX's errors as umbra's, and the log of what the bridge cannot return.
// include/umbra/base/bridge/optix/optix.h says what OptiX is.
//
// This bridge is linked into the GPU module, a library that umbra loads as it
// runs, and which links no umbra module. So the bridge's errors are messages,
// as the module's are, and the module hands the bridge the function to log
// through (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md). The CUDA
// bridge does the same (include/umbra/base/bridge/cuda/errors.h).

#pragma once

#include <optix_types.h>

#include <expected>
#include <format>
#include <string>
#include <string_view>

#include "umbra/base/core/lazy_format.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log_hook.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::optix {

// A value, or the message of the error that prevented it.
template <typename T>
using Result = std::expected<T, std::string>;

// Fails with OptiX's message when `result` is not OPTIX_SUCCESS. The
// message reads "OptiX: <what>: <message> (<name>)". Only a failure formats
// `what`.
[[nodiscard]] Result<void> Check(OptixResult result,
                                 const core::LazyFormat& what);

// Fails as above, and formats `what` with `args` only when `result` is not
// OPTIX_SUCCESS. Every call of the bridge that takes `what` and its `args`
// formats them only when it fails. A call that succeeds allocates nothing.
template <typename... Args>
[[nodiscard]] Result<void> Check(OptixResult result,
                                 std::format_string<Args...> what,
                                 const Args&... args) {
  return Check(result,
               core::LazyFormat(what.get(), std::make_format_args(args...)));
}

// Whether `message` holds a message of Check that says OptiX ran out of the
// host's memory (OPTIX_ERROR_HOST_OUT_OF_MEMORY). The bridge's errors are
// messages, so the test looks for the error's name, which Check writes.
// OptiX's GPU memory comes from the CUDA bridge, whose IsOutOfMemory tells
// when it runs out.
[[nodiscard]] bool IsOutOfMemory(std::string_view message);

// Sets where the bridge logs what it cannot return: a context's messages
// and the compiler's. The code the bridge is linked into hands it `log`.
// After this call, the bridge logs the messages of `threshold` and more
// severe ones through `log`. While `log` is null, the bridge logs nothing.
void SetLog(diagnostic::LogFunction UMBRA_NULLABLE log,
            diagnostic::LogLevel threshold);

}  // namespace umbra::base::bridge::optix

UMBRA_ASSUME_NONNULL_END
