// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What PassCounter::ForEachBatch has a device do before its feed waits: hand
// its film over, through the loop's idle callable, and time the wait. See
// include/umbra/contract/pass/pass_counter.h for the loop, and
// include/umbra/contract/pass/pass_feed.h for FeedIdle.

#pragma once

#include <chrono>
#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/pass_feed.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// A FeedIdle that calls a copy of `Idle`, a callable that returns a
// Result. It keeps the first failure. Once a call fails, it calls `Idle`
// no more.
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

  // The time since the first BeforeWait after the last call, when the
  // feed waited since. Zero otherwise. Reads the clock only after a wait.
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
