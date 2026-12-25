// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a user can cancel a run whose first frame has not begun. The rule of the
// two Ctrl-C is in include/umbra/coordinator/run/cancel_confirmation.h. Here is
// who applies it that early.
//
// The problem. The coordinator node's thread applies the rule, once per round.
// But the rounds begin with the first frame. Before it, that thread prepares
// the run: it opens the stage, which may take minutes in one call. It cannot
// look at the interrupts in the middle of that call.
//
// The solution. Another thread, the cancel watch, looks in its place. It looks
// every kCancelLookInterval, until the run is prepared:
//
//   coordinator node  │ opens the stage … │ rounds: look, look, look …
//   cancel watch      │ look, look, look  │
//                                         └─ the watch ends first
//
// Both use the same CancelConfirmation, and never at the same time. So a cancel
// that is pending as the first frame begins stays pending, for the time it has
// left.
//
// A cancel that is confirmed this early does not stop the call under way. The
// first round finds it, and ends the run.

#pragma once

#include <chrono>
#include <thread>

#include "umbra/base/core/safety.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/run/cancel_confirmation.h"
#include "umbra/network/protocol/liveness.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// How long the watch sleeps between two looks. To a user, the prompt then shows
// at once. A Ctrl-C counts from the look that finds it, so the 5 s between two
// Ctrl-C are off by about this much at most.
inline constexpr std::chrono::milliseconds kCancelLookInterval{10};

// Looks for interrupts on a thread of its own, from its construction to its
// destruction.
class CancelWatch {
 public:
  // Has `confirmation` look at `control`, with the time of `clock`. All three
  // outlive the watch. Nobody else uses `confirmation` while the watch lives.
  CancelWatch(checkpoint::RunControl& control UMBRA_LIFETIME_CAPTURE_BY_THIS,
              CancelConfirmation& confirmation UMBRA_LIFETIME_CAPTURE_BY_THIS,
              const network::protocol::Clock& clock
                  UMBRA_LIFETIME_CAPTURE_BY_THIS);
  CancelWatch(const CancelWatch&) = delete;
  CancelWatch& operator=(const CancelWatch&) = delete;
  CancelWatch(CancelWatch&&) = delete;
  CancelWatch& operator=(CancelWatch&&) = delete;
  // Stops the thread, and waits until it has ended.
  ~CancelWatch() = default;

 private:
  std::jthread thread_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
