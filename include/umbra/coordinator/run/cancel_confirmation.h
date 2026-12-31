// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a user cancels a run. To cancel is to stop a run at once: nothing more of
// the frame in progress is written, and no file is deleted. What rendered since
// the last checkpoint is lost. This file owns the rule: Ctrl-C cancels only
// when a second Ctrl-C comes within 5 s of the first
// (docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md, "The
// signals").
//
// The problem. A cancel throws away up to 15 minutes of render on every device
// of a run, which is a lot on a large cluster. But Ctrl-C is a key that people
// press by reflex, or in the wrong terminal. One slip must not cost that much.
//
// The solution. The first Ctrl-C only asks. A prompt says "Ctrl-C again within
// 5 s to cancel", and counts down. A second Ctrl-C in that time cancels the
// run. Without one, the prompt goes away, and the run has rendered on all the
// while.
//
// Two other keys need no second press. Ctrl-Z suspends the run, which can then
// be resumed (include/umbra/coordinator/run/coordinator_node.h). So does the
// signal SIGTERM. Ctrl-\ (SIGQUIT) ends umbra at once, and leaves the last
// checkpoint (docs/adr/0033-diagnostic-signals-are-handled-in-process.md).
//
// Who counts, and who decides. The operating system tells umbra of a Ctrl-C
// with a signal, SIGINT. It stops whatever thread it likes, in the middle of
// anything, and runs a function there, the signal handler. So a handler may do
// very little. This one only adds 1 to a count (RunControl,
// include/umbra/coordinator/checkpoint/checkpoint.h). The coordinator node
// decides. It looks at the count again and again, with its own clock at hand.
// Say that n interrupts are new since the last look:
//
//   no cancel is pending:
//     n = 0          ─▶ nothing
//     n = 1          ─▶ a cancel is pending for 5 s; the prompt shows
//     n ≥ 2          ─▶ cancelled
//   a cancel is pending:
//     5 s are over   ─▶ no longer pending; then n counts as above
//     n = 0          ─▶ still pending; the prompt counts down
//     n ≥ 1          ─▶ cancelled
//
// The deadline comes first. So a second Ctrl-C that is seen after the 5 s asks
// anew, and does not cancel.
//
// Rounds. A round takes one message, or rests 1 ms when there is none
// (src/coordinator/run/members.h). So the coordinator node looks many times per
// second while frames render. Two other times differ:
//
// - Before the first frame, it opens the stage, which may take minutes. Another
//   thread looks in its place, a hundred times per second
//   (src/coordinator/run/cancel_watch.h). So the prompt and the 5 s are the
//   same. A run that is cancelled then ends once the stage is open.
// - After the last frame has rendered, while its write ends, nobody looks. A
//   Ctrl-C then changes nothing, and the run completes.
//
// Once the run stops, for a suspend or a cancel, no cancel is pending any more.
// So a suspend never turns into a cancel. The handler counts no interrupt from
// then on.
//
// The prompt. It is the progress notice, a message that stays in view
// (base::diagnostic::SetProgressNotice). The app decides how it looks
// (apps/umbra/progress_output.h). On a terminal, it ends the progress line,
// where log lines cannot scroll it away. While no progress line shows, as when
// the stage opens, it is a line of its own. In a log file or a pipe, one line
// says it once.

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

#include "umbra/base/core/safety.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// How long a first Ctrl-C waits for the second that confirms the cancel.
inline constexpr std::chrono::seconds kCancelWindow{5};

// Where a run's cancel stands, as CancelConfirmation::Look returns it.
enum class CancelState : std::uint8_t {
  // No cancel is pending. The run renders on, or stops in another way.
  kNone,
  // A first Ctrl-C waits for its confirmation, until the deadline.
  kPending,
  // The cancel is confirmed, and the run is asked to cancel
  // (RunControl::Request).
  kCancelled,
};

// The prompt of a pending cancel with `left` to go, such as "Ctrl-C again
// within 3 s to cancel". The seconds round up, and are at least 1.
std::string CancelPrompt(std::chrono::steady_clock::duration left);

// Decides about the cancel of a run, as the file description says. It requests
// the cancel, and shows and takes away the prompt. One thread at a time calls
// it: the cancel watch before the first frame, then the coordinator node's
// thread, once per round.
class CancelConfirmation {
 public:
  // No cancel is pending, and no interrupt is seen.
  CancelConfirmation() = default;
  CancelConfirmation(const CancelConfirmation&) = delete;
  CancelConfirmation& operator=(const CancelConfirmation&) = delete;
  CancelConfirmation(CancelConfirmation&&) = delete;
  CancelConfirmation& operator=(CancelConfirmation&&) = delete;
  // Takes the prompt away, if one is shown.
  ~CancelConfirmation();

  // Takes the interrupts that `control` counted since the last look, and
  // applies the rule. `now` is the time on the coordinator node's clock. A
  // confirmed cancel is requested of `control`. The prompt is shown, moved on
  // or taken away. Returns where the cancel stands.
  CancelState Look(checkpoint::RunControl& control,
                   std::chrono::steady_clock::time_point now);

 private:
  // Shows the prompt of a cancel pending with `left` to go. It sets the notice
  // only when the text changes, so once per second.
  void Prompt(std::chrono::steady_clock::duration left);
  // Ends the pending cancel, and takes its prompt away.
  void Withdraw();

  // The interrupts seen by the last look, as RunControl counts them.
  std::uint32_t seen_ = 0;
  // When the pending cancel lapses. None when no cancel is pending.
  std::optional<std::chrono::steady_clock::time_point> deadline_;
  // The prompt shown for the pending cancel. Empty while no prompt shows.
  std::string shown_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
