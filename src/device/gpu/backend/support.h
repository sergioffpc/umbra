// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What every part of the GPU module shares: how it logs, and how it says what
// went wrong.
//
// The module is a shared library apart from the umbra binary, and has no access
// to umbra's log. The loader hands it a function to log through
// (include/umbra/device/gpu/module_abi.h). Errors are messages, which the entry
// points of the module turn into a ModuleStatus.

#pragma once

#include <concepts>
#include <expected>
#include <format>
#include <source_location>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/log_hook.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// The module's log: umbra's log function and the gpu component's threshold.
// The loader hands them over before any other call (ModuleApi::set_log).
// There is one log per process, for every device of the module. Nothing is
// logged until it is set.
base::diagnostic::LogHook& Logging();

// A format string and the source line it is written on. The compiler makes it
// where Log is called, so each message names the file and line of that call,
// and not of Log itself.
template <typename... Args>
struct LocatedFormat {
  template <typename Text>
    requires std::convertible_to<const Text&, std::string_view>
  // A string literal converts to it, as to std::format_string.
  // NOLINTBEGIN(cppcoreguidelines-explicit-constructor): see above.
  // NOLINTBEGIN(misc-explicit-constructor): see above.
  // NOLINTBEGIN(google-explicit-constructor): see above.
  consteval LocatedFormat(const Text& text, std::source_location location =
                                                std::source_location::current())
      : format(text), location(location) {}
  // NOLINTEND(google-explicit-constructor)
  // NOLINTEND(misc-explicit-constructor)
  // NOLINTEND(cppcoreguidelines-explicit-constructor)

  // The message's format, checked against `Args` at compile time.
  std::format_string<Args...> format;
  // Where the call to Log is written.
  std::source_location location;
};

// Logs a message through umbra, and formats it only when it is shown. Below
// the gpu component's threshold, or before the log is set, it costs a
// comparison and no allocation.
template <typename... Args>
void Log(base::diagnostic::LogLevel level,
         LocatedFormat<std::type_identity_t<Args>...> format, Args&&... args) {
  if (const base::diagnostic::LogFunction UMBRA_NULLABLE log =
          Logging().For(level);
      log != nullptr) {
    log(level, std::format(format.format, std::forward<Args>(args)...),
        {.file = format.location.file_name(), .line = format.location.line()});
  }
}

// The oldest GPU architecture that the module is built for, sm_120, as the
// major version of its compute capability. Older GPUs are described, but
// not usable.
inline constexpr int kMinComputeCapabilityMajor = 12;

// Errors inside the module are messages, as the errors of the bridges to
// CUDA and OptiX are. The entry points turn them into a ModuleStatus.
template <typename T>
using Result = std::expected<T, std::string>;

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
