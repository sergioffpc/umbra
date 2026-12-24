// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The CUDA runtime's errors as umbra's, and the log of what the bridge cannot
// return. include/umbra/base/bridge/cuda/runtime.h says what CUDA is.
//
// Why the errors are text. Elsewhere in umbra a failure is a core::Error
// (include/umbra/base/core/error.h). This bridge is linked into the GPU module,
// a library that umbra loads as it runs, and which links no umbra module. So
// the bridge's errors are messages, as the module's are. For the same reason
// the bridge cannot call umbra's log. The GPU module hands it the function to
// log through (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).

#pragma once

#include <driver_types.h>

#include <expected>
#include <format>
#include <string>
#include <string_view>

#include "umbra/base/core/lazy_format.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log_hook.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::cuda {

// A value, or the message of the error that prevented it.
template <typename T>
using Result = std::expected<T, std::string>;

// Fails with the CUDA runtime's message when `error` is not cudaSuccess.
// The message reads "CUDA: <what>: <message> (<name>)". Only a failure
// formats `what`.
[[nodiscard]] Result<void> Check(cudaError_t error,
                                 const core::LazyFormat& what);

// Fails as above, and formats `what` with `args` only when `error` is not
// cudaSuccess. Every call of the bridge that takes `what` and its `args`
// formats them only when it fails. A call that succeeds allocates nothing.
template <typename... Args>
[[nodiscard]] Result<void> Check(cudaError_t error,
                                 std::format_string<Args...> what,
                                 const Args&... args) {
  return Check(error,
               core::LazyFormat(what.get(), std::make_format_args(args...)));
}

// Whether `message` holds a message of Check that says the runtime ran out
// of the GPU's memory (cudaErrorMemoryAllocation). The bridge's errors are
// messages, so the test looks for the error's name, which Check writes.
[[nodiscard]] bool IsOutOfMemory(std::string_view message);

// Sets where the bridge logs what it cannot return, such as a release that
// fails in a destructor. The code the bridge is linked into hands it `log`.
// After this call, the bridge logs the messages of `threshold` and more
// severe ones through `log`. While `log` is null, the bridge logs nothing.
void SetLog(diagnostic::LogFunction UMBRA_NULLABLE log,
            diagnostic::LogLevel threshold);

}  // namespace umbra::base::bridge::cuda

UMBRA_ASSUME_NONNULL_END
