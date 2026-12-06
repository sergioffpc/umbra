// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator of a render confirms a cancel: the owner of the rule
// that Ctrl-C cancels only when a second Ctrl-C follows the first within
// kCancelWindow
// (docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md, "The
// signals").
//
// Why a confirmation. A cancel throws away the frame in progress and the
// checkpoint, hours of render perhaps, and Ctrl-C is the key a user presses
// by reflex, or by mistake in the wrong terminal. Ctrl-Z, or SIGTERM,
// suspends instead, which loses nothing, so it needs no confirmation; and
// Ctrl-\ (SIGQUIT) stays the way to end umbra at once
// (docs/adr/0033-diagnostic-signals-are-handled-in-process.md).
//
// The rule. A signal handler can only count: it may touch nothing but a
// lock-free atomic, and has no clock it may compare. So SIGINT only adds
// one to RunControl's count of interrupts (include/umbra/render/checkpoint.h),
// and the coordinator looks at that count each round, on its own clock,
// which a test steps by hand:
//
//   no cancel pending, n new interrupts:
//     n = 0  ─► nothing
//     n = 1  ─► pending, until now + kCancelWindow; the prompt shows
//     n ≥ 2  ─► cancelled: two arrived between two looks
//   cancel pending, until d:
//     now ≥ d          ─► no longer pending; the prompt goes, and the next
//                         interrupt asks again
//     else, n ≥ 1      ─► cancelled
//     else             ─► still pending; the countdown moves on
//
// The deadline is checked before the new interrupts, so that a second
// Ctrl-C the coordinator first sees after the window has closed asks again
// rather than cancels. The coordinator looks every millisecond or so
// (include/umbra/coordinator/members.h), so the window is the user's 5
// seconds to within that. Once the run stops, suspending or cancelling,
// nothing is pending: a suspend is never turned into a cancel, and the
// handler itself says that the run already stops.
//
// The prompt. On a terminal whose progress line is drawn in place, the
// line ends with the countdown, "| Ctrl-C again within 3 s to cancel",
// redrawn as the seconds pass (core::SetProgressSuffix), so that the log
// lines written meanwhile cannot scroll it away; it goes when the cancel is
// no longer pending. Elsewhere, in a log or a pipe, or with -q, one line
// says the same once.

#ifndef UMBRA_COORDINATOR_CANCEL_CONFIRMATION_H_
#define UMBRA_COORDINATOR_CANCEL_CONFIRMATION_H_

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

#include "umbra/core/safety.h"
#include "umbra/render/checkpoint.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// How long a first Ctrl-C waits for the second that confirms the cancel.
inline constexpr std::chrono::seconds kCancelWindow{5};

// Where a run's cancel stands, as CancelConfirmation::Look gives it.
enum class CancelState : std::uint8_t {
  // None is pending: the run renders on, or stops otherwise.
  kNone,
  // A first Ctrl-C waits for its confirmation, until the deadline.
  kPending,
  // Confirmed: the run was asked to cancel (RunControl::Request).
  kCancelled,
};

// The prompt of a pending cancel with `left` to go: "Ctrl-C again within
// 3 s to cancel", the seconds rounded up, so that it never says 0.
std::string CancelPrompt(std::chrono::steady_clock::duration left);

// The confirmation of a run's cancel, on the coordinator's thread: takes
// the interrupts its signal handler counts, requests the cancel once one
// is confirmed, and shows the prompt while one is pending. Its destruction
// takes a prompt still shown away.
class CancelConfirmation {
 public:
  // Nothing pending, no interrupt seen.
  CancelConfirmation() = default;
  CancelConfirmation(const CancelConfirmation&) = delete;
  CancelConfirmation& operator=(const CancelConfirmation&) = delete;
  CancelConfirmation(CancelConfirmation&&) = delete;
  CancelConfirmation& operator=(CancelConfirmation&&) = delete;
  // Takes the countdown off the progress line, if it is there.
  ~CancelConfirmation();

  // Takes the interrupts `control` counted since the last look, at `now`
  // on the coordinator's clock, by the rule above: starts a pending
  // cancel, confirms it, requesting the cancel of `control`, or lets it
  // lapse; and shows, moves on or takes away the prompt. Gives where the
  // cancel stands.
  CancelState Look(render::RunControl& control,
                   std::chrono::steady_clock::time_point now);

 private:
  // Shows the prompt of a cancel pending with `left` to go: on the
  // progress line, redrawn when its seconds change, or as one log line the
  // first time.
  void Prompt(std::chrono::steady_clock::duration left);
  // Ends the pending cancel, and takes its countdown off the progress line.
  void Withdraw();

  // The interrupts seen by the last look, as RunControl counts them.
  std::uint32_t seen_ = 0;
  // When the pending cancel lapses; none when no cancel is pending.
  std::optional<std::chrono::steady_clock::time_point> deadline_;
  // The prompt shown for the pending cancel, empty before it is shown.
  std::string shown_;
};

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_COORDINATOR_CANCEL_CONFIRMATION_H_
