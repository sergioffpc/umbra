// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A log for code that cannot call umbra's log itself.
//
// The problem. The GPU module is a library of its own, which umbra loads as it
// runs. It links no module of umbra, and neither do the bridges to CUDA and
// OptiX inside it. So they cannot call the functions of
// include/umbra/base/diagnostic/log.h. They still have messages to log, such as
// what the OptiX compiler writes.
//
// The solution. umbra hands the module a pointer to a function that logs, and
// the least severe level that is shown. A LogHook keeps both. The module logs
// through its hook, and the function passes the message to umbra's log. The
// hook knows the level, so the module does not make a message that nobody
// wants.
//
// The file is header-only, because the module can link nothing of umbra.

#pragma once

#include <atomic>
#include <source_location>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::diagnostic {

// A function that logs `message` at `level`, from the source line that
// `origin` names.
using LogFunction = void (*)(LogLevel level, std::string_view message,
                             LogOrigin origin);

// The function that a log goes through, and the least severe level it
// shows. Nothing is logged while the function is null. Any thread may log
// through the hook, and set it.
class LogHook {
 public:
  // Logs through `log` from now on. The hook shows the messages of
  // `threshold` and the more severe ones.
  void Set(LogFunction UMBRA_NULLABLE log, LogLevel threshold) {
    threshold_.store(threshold, std::memory_order_relaxed);
    log_.store(log, std::memory_order_relaxed);
  }

  // The function that logs a message of `level`. Null when the level is not
  // shown, so the caller need not make the message.
  [[nodiscard]] LogFunction UMBRA_NULLABLE For(LogLevel level) const {
    if (level > threshold_.load(std::memory_order_relaxed)) {
      return nullptr;
    }
    return log_.load(std::memory_order_relaxed);
  }

  // Logs `message` at `level`, from the caller's line, when the level is
  // shown.
  void Log(
      LogLevel level, std::string_view message,
      std::source_location location = std::source_location::current()) const {
    if (const LogFunction UMBRA_NULLABLE log = For(level); log != nullptr) {
      log(level, message,
          {.file = location.file_name(), .line = location.line()});
    }
  }

 private:
  // The function that messages go through. Null logs nothing.
  std::atomic<LogFunction> log_{nullptr};
  // The least severe level shown. It matters only once Set gives a function.
  std::atomic<LogLevel> threshold_{LogLevel::kError};
};

}  // namespace umbra::base::diagnostic

UMBRA_ASSUME_NONNULL_END
