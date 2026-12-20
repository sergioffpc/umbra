// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node confirms a cancel. This file owns the rule: Ctrl-C
// cancels only when a second Ctrl-C follows the first within kCancelWindow
// (docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md,
// "The signals").
//
// Why a confirmation. A cancel throws away the frame in progress and the
// checkpoint, perhaps hours of render. Yet a user presses Ctrl-C by reflex,
// or by mistake in the wrong terminal. Two other keys need no confirmation:
//
// - Ctrl-Z, or SIGTERM, suspends the run, which loses nothing.
// - Ctrl-\ (SIGQUIT) ends umbra at once
//   (docs/adr/0033-diagnostic-signals-are-handled-in-process.md).
//
// The rule. A signal handler can only count. It may touch nothing but a
// lock-free atomic, and it has no clock to compare. So SIGINT only adds one
// to RunControl's count of interrupts
// (include/umbra/coordinator/checkpoint/checkpoint.h). The coordinator node
// looks at that count each round, on its own clock. A test steps that clock by
// hand. With n new interrupts since the last look:
//
//   no cancel pending:
//     n = 0          ─► nothing
//     n = 1          ─► pending until now + kCancelWindow; the prompt shows
//     n ≥ 2          ─► cancelled: two arrived between two looks
//   cancel pending until d:
//     now ≥ d        ─► no longer pending; the prompt goes, and the next
//                       interrupt asks again
//     else, n ≥ 1    ─► cancelled
//     else           ─► still pending; the countdown moves on
//
// The coordinator node checks the deadline before the new interrupts. So a
// second Ctrl-C that the coordinator node first sees after the window closes
// asks again, rather than cancels. The coordinator node looks about every
// millisecond (src/coordinator/run/members.h). So the user's window is 5 s, to
// within a millisecond.
//
// Once the run stops, by a suspend or a cancel, no cancel is pending. A
// suspend never turns into a cancel. The signal handler itself says that
// the run already stops.
//
// The prompt. While a cancel is pending, its countdown is the progress
// notice (base::diagnostic::SetProgressNotice), such as "Ctrl-C again within 3
// s to cancel". The coordinator node sets the notice again as the seconds pass.
// It takes the notice away when the cancel is no longer pending. The app keeps
// the notice in view (apps/umbra/progress_output.h):
//
// - On a terminal, the notice ends the progress line. Log lines written
//   meanwhile cannot scroll it away.
// - In a log or a pipe, one line says the same, once.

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
// within 3 s to cancel". The seconds round up, so the prompt never says 0.
std::string CancelPrompt(std::chrono::steady_clock::duration left);

// The confirmation of a run's cancel, on the coordinator node's thread. It
// takes the interrupts that the signal handler counts. It requests the cancel
// once the cancel is confirmed. It shows the prompt while a cancel is pending.
// Its destructor takes away a prompt still shown.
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

  // Takes the interrupts `control` counted since the last look, at `now` on
  // the coordinator node's clock. It applies the rule of the file description:
  //
  // - It starts a pending cancel, confirms one, or lets one lapse. A
  //   confirmed cancel is requested of `control`.
  // - It shows the prompt, moves it on, or takes it away.
  //
  // Returns where the cancel stands.
  CancelState Look(checkpoint::RunControl& control,
                   std::chrono::steady_clock::time_point now);

 private:
  // Shows the prompt of a cancel pending with `left` to go, as the progress
  // notice. Sets the notice again only when its seconds change.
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
