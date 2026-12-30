// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How SIGINT and SIGTERM ask `umbra join`, `umbra encode` and `umbra denoise`
// to stop.
//
// The problem. A signal interrupts a thread anywhere, even one in code that
// must not block, so the function that handles it may touch nothing but a
// lock-free atomic. But a command stops through a stop token, whose request
// may wake other threads, and a second signal needs a line written.
//
// The solution. There are two parts:
//
// 1. The handler of SIGINT and SIGTERM sets flags, and makes no call.
//    IsStopRequested reads the flag of the stop.
// 2. A StopWatch is a thread that watches the flags. Once the stop's flag is
//    set, it requests the stop of its token, and the command stops cleanly.
//    It goes on watching, and writes the line of a second signal.
//
// A second signal. A command chooses what a signal does once a stop is
// requested (RepeatedStop):
//
// - `umbra join` ends at once, as the signal's default action does.
// - `umbra encode` and `umbra denoise` go on stopping. The StopWatch says so,
//   within kStopPoll, with the line "already stopping; Ctrl-\ ends at once",
//   since only Ctrl-\ (SIGQUIT) ends umbra at once
//   (docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md,
//   apps/umbra/thread_stacks.h). On a terminal, the line first clears the
//   progress line.
//
// `umbra render` takes its signals in its own way, which
// include/umbra/coordinator/checkpoint/checkpoint.h owns.

#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <stop_token>
#include <thread>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// What a stop signal does once a stop is requested.
enum class RepeatedStop : std::uint8_t {
  // It ends umbra at once, as the signal's default action does.
  kEndsAtOnce,
  // It changes nothing, and the StopWatch says that umbra is already
  // stopping.
  kSaysAlreadyStopping,
};

// How often a StopWatch looks for a stop request.
inline constexpr std::chrono::milliseconds kStopPoll{50};

// Installs the handler of SIGINT and SIGTERM, which requests a stop. A
// signal after the first does what `repeated` says. With kEndsAtOnce, a
// signal interrupts the system call that it lands in, so that a wait sees
// the request. With kSaysAlreadyStopping, SA_RESTART resumes the system call.
// A command calls it once. Fails with kUnavailable when the system refuses
// the handler.
[[nodiscard]] std::expected<void, base::core::Error> HandleStopSignals(
    RepeatedStop repeated);

// Whether SIGINT or SIGTERM has requested a stop.
[[nodiscard]] bool IsStopRequested();

// A thread that turns a stop signal into the stop of its token, and says when
// a stop signal comes again. It looks every kStopPoll, while it lives, and a
// last time as it ends.
class StopWatch {
 public:
  StopWatch();
  StopWatch(const StopWatch&) = delete;
  StopWatch& operator=(const StopWatch&) = delete;
  StopWatch(StopWatch&&) = delete;
  StopWatch& operator=(StopWatch&&) = delete;
  ~StopWatch() = default;

  // The token whose stop a signal requests.
  [[nodiscard]] std::stop_token stop() const { return stop_.get_token(); }

 private:
  std::stop_source stop_;
  // The watching thread. It is declared last, so it stops before the
  // members it uses are destroyed.
  std::jthread watching_;
};

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END
