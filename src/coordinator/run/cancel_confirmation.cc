// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a second Ctrl-C confirms a cancel. The rule is in
// include/umbra/coordinator/run/cancel_confirmation.h. One look takes these
// steps:
//
// 1. Take the count of interrupts less the count of the last look. The count
//    wraps around at 2³², and the difference of two unsigned counts is right
//    all the same.
// 2. If the run already stops, no cancel is pending. Take the prompt away.
// 3. If a cancel is pending and its deadline has passed, drop it.
// 4. If an interrupt is new, it confirms the pending cancel, or starts one. Two
//    new ones cancel by themselves.
// 5. While a cancel is pending, show the seconds left.

#include "umbra/coordinator/run/cancel_confirmation.h"

#include <chrono>
#include <cstdint>
#include <format>
#include <string>
#include <utility>

#include "umbra/base/diagnostic/progress.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"

namespace umbra::coordinator::run {

std::string CancelPrompt(std::chrono::steady_clock::duration left) {
  const auto seconds = std::chrono::ceil<std::chrono::seconds>(left).count();
  return std::format("Ctrl-C again within {} s to cancel",
                     seconds < 1 ? 1 : seconds);
}

CancelConfirmation::~CancelConfirmation() { Withdraw(); }

CancelState CancelConfirmation::Look(
    checkpoint::RunControl& control,
    std::chrono::steady_clock::time_point now) {
  const std::uint32_t counted = control.interrupts();
  const std::uint32_t fresh = counted - seen_;
  seen_ = counted;
  if (control.requested() != checkpoint::RunStop::kNone) {
    Withdraw();
    return control.requested() == checkpoint::RunStop::kCancel
               ? CancelState::kCancelled
               : CancelState::kNone;
  }
  if (deadline_.has_value() && now >= *deadline_) {
    Withdraw();
  }
  if (fresh >= 2 || (fresh == 1 && deadline_.has_value())) {
    Withdraw();
    control.Request(checkpoint::RunStop::kCancel);
    return CancelState::kCancelled;
  }
  if (fresh == 1) {
    deadline_ = now + kCancelWindow;
  }
  if (!deadline_.has_value()) {
    return CancelState::kNone;
  }
  Prompt(*deadline_ - now);
  return CancelState::kPending;
}

void CancelConfirmation::Prompt(std::chrono::steady_clock::duration left) {
  std::string prompt = CancelPrompt(left);
  if (prompt == shown_) {
    return;
  }
  base::diagnostic::SetProgressNotice(prompt);
  shown_ = std::move(prompt);
}

void CancelConfirmation::Withdraw() {
  deadline_.reset();
  if (!shown_.empty()) {
    base::diagnostic::SetProgressNotice({});
  }
  shown_.clear();
}

}  // namespace umbra::coordinator::run
