// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the handler of SIGINT and SIGTERM requests a stop, and how a StopWatch
// passes it on. apps/umbra/stop_signals.h explains both.

#include "stop_signals.h"

// sigaction and its flags are POSIX's, which <csignal> does not declare.
// NOLINTNEXTLINE(modernize-deprecated-headers): see above.
#include <signal.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <expected>
#include <format>
#include <stop_token>
#include <string_view>
#include <system_error>
#include <thread>

#include "umbra/base/core/error.h"
#include "umbra/base/thread/thread_setup.h"

namespace umbra {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// Whether SIGINT or SIGTERM requests a stop. The handler sets it, and the
// watcher reads it. A signal handler reaches nothing but a global. A lock-free
// atomic is both async-signal-safe and safe across threads.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
std::atomic<bool> stop_requested{false};
static_assert(std::atomic<bool>::is_always_lock_free);

// What a signal after the first does. HandleStopSignals sets it before it
// installs the handler, which only reads it.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
RepeatedStop repeated_stop = RepeatedStop::kEndsAtOnce;

// Whether stderr is a terminal. HandleStopSignals reads it as it installs the
// handler, so the handler asks the system nothing.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
bool stderr_is_terminal = false;

// The line that a signal prints once a stop is requested, with
// kSaysAlreadyStopping. When stderr is a terminal, the line first returns to
// the start of the line and clears it with ESC [ K, which takes the progress
// line away. The next redraw draws it again below.
std::string_view AlreadyStopping() {
  static constexpr std::string_view kLine =
      "\r\x1b[Kalready stopping; Ctrl-\\ ends at once\n";
  // The "\r\x1b[K" before the text.
  static constexpr std::size_t kClear = 4;
  return stderr_is_terminal ? kLine : kLine.substr(kClear);
}

// The handler of SIGINT and SIGTERM. It requests a stop. With
// kSaysAlreadyStopping, a signal that finds the stop requested writes
// AlreadyStopping. It makes only async-signal-safe calls: atomics, and write.
// It keeps errno for the thread it interrupts.
void RequestStop(int /*signal*/) {
  const int saved = errno;
  if (stop_requested.exchange(true) &&
      repeated_stop == RepeatedStop::kSaysAlreadyStopping) {
    const std::string_view line = AlreadyStopping();
    // Nothing is left to do if the line cannot be written.
    [[maybe_unused]] const auto written =
        write(STDERR_FILENO, line.data(), line.size());
  }
  errno = saved;
}

// Requests the stop of `stop` once a signal requests a stop. It looks every
// kStopPoll, until `watching` asks it to end.
void Watch(const std::stop_token& watching, std::stop_source stop) {
  base::thread::ConfigureThread("stop watch");
  while (!watching.stop_requested()) {
    if (stop_requested.load()) {
      stop.request_stop();
      return;
    }
    std::this_thread::sleep_for(kStopPoll);
  }
}

}  // namespace

std::expected<void, Error> HandleStopSignals(RepeatedStop repeated) {
  repeated_stop = repeated;
  stderr_is_terminal = isatty(STDERR_FILENO) == 1;
  struct sigaction action{};
  action.sa_handler = RequestStop;
  sigemptyset(&action.sa_mask);
  action.sa_flags = static_cast<int>(
      repeated == RepeatedStop::kEndsAtOnce ? SA_RESETHAND : SA_RESTART);
  if (sigaction(SIGINT, &action, nullptr) != 0 ||
      sigaction(SIGTERM, &action, nullptr) != 0) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("cannot handle SIGINT and SIGTERM: {}",
                          std::system_category().message(errno))));
  }
  return {};
}

bool IsStopRequested() { return stop_requested.load(); }

StopWatch::StopWatch()
    : watching_([source = stop_](const std::stop_token& watching) {
        Watch(watching, source);
      }) {}

}  // namespace umbra
