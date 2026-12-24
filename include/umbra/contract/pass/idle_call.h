// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a device does as it is about to wait for passes: it hands its film over,
// and notes when the wait begins. PassCounter::ForEachBatch
// (include/umbra/contract/pass/pass_counter.h) gives an IdleCall to the feed,
// and the feed calls it before it waits.
// include/umbra/contract/pass/pass_feed.h says why the film has to go first.

#pragma once

#include <chrono>
#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/pass_feed.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// A FeedIdle that calls a copy of `Idle`, the callable that hands the film
// over. `Idle` returns a Result. Once a call fails, IdleCall keeps the failure
// and calls `Idle` no more.
template <typename Result, typename Idle>
class IdleCall final : public FeedIdle {
 public:
  // Tells `log` when each wait begins. `log` outlives the call.
  IdleCall(const Idle& idle, BatchLog& log UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : idle_(idle), log_(&log) {}

  void BeforeWait() override {
    if (result_.has_value()) {
      result_ = idle_();
    }
    // The wait starts once the film is handed over. The hand-over is the
    // device's work, not a wait.
    if (!wait_start_.has_value()) {
      wait_start_ = std::chrono::steady_clock::now();
      log_->WaitBegan(*wait_start_);
    }
  }

  // Success, or the first failure.
  [[nodiscard]] const Result& result() const UMBRA_LIFETIMEBOUND {
    return result_;
  }

  // How long the device has waited since the last TakeWait: from the first
  // BeforeWait after it until now. Zero when the feed did not wait. Reads the
  // clock only after a wait.
  [[nodiscard]] std::chrono::steady_clock::duration TakeWait() {
    if (!wait_start_.has_value()) {
      return {};
    }
    const auto waited = std::chrono::steady_clock::now() - *wait_start_;
    wait_start_.reset();
    return waited;
  }

 private:
  Idle idle_;
  // The device's log, which hears when each wait begins.
  BatchLog* log_;
  Result result_;
  // When the feed began to wait, since the last TakeWait. None when the
  // feed has not waited.
  std::optional<std::chrono::steady_clock::time_point> wait_start_;
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
