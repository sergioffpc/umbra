// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a second Ctrl-C confirms a cancel. The rule and its prompt are in
// include/umbra/coordinator/cancel_confirmation.h.
//
// 1. Read the interrupts counted since the last look. They are the
//    difference of two counts, which wraps around safely.
// 2. A run that already stops has no cancel pending. Take the prompt away.
// 3. A pending cancel whose deadline has passed lapses first.
// 4. Then a new interrupt confirms a pending cancel, or starts one. Two new
//    interrupts at once confirm each other.
// 5. A pending cancel sets its prompt as the progress notice. It sets the
//    notice again only when the text changes.

#include "umbra/coordinator/cancel_confirmation.h"

#include <chrono>
#include <cstdint>
#include <format>
#include <string>
#include <utility>

#include "umbra/core/progress.h"
#include "umbra/render/checkpoint.h"

namespace umbra::coordinator {

std::string CancelPrompt(std::chrono::steady_clock::duration left) {
  const auto seconds = std::chrono::ceil<std::chrono::seconds>(left).count();
  return std::format("Ctrl-C again within {} s to cancel",
                     seconds < 1 ? 1 : seconds);
}

CancelConfirmation::~CancelConfirmation() { Withdraw(); }

CancelState CancelConfirmation::Look(
    render::RunControl& control, std::chrono::steady_clock::time_point now) {
  const std::uint32_t counted = control.interrupts();
  const std::uint32_t fresh = counted - seen_;
  seen_ = counted;
  if (control.requested() != render::RunStop::kNone) {
    Withdraw();
    return control.requested() == render::RunStop::kCancel
               ? CancelState::kCancelled
               : CancelState::kNone;
  }
  if (deadline_.has_value() && now >= *deadline_) {
    Withdraw();
  }
  if (fresh >= 2 || (fresh == 1 && deadline_.has_value())) {
    Withdraw();
    control.Request(render::RunStop::kCancel);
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
  core::SetProgressNotice(prompt);
  shown_ = std::move(prompt);
}

void CancelConfirmation::Withdraw() {
  deadline_.reset();
  if (!shown_.empty()) {
    core::SetProgressNotice({});
  }
  shown_.clear();
}

}  // namespace umbra::coordinator
