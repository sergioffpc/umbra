// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A bell: how a thread that waits for any of several things to change is
// woken by the threads that change them, with no poll, and without either
// side taking a lock of the other's. Header-only.
//
// The bell is a count that only grows, wrapping around. A thread that
// changes something a waiter looks at rings it after the change: one
// atomic increment and a wake of the threads waiting, with no lock, so it
// may ring holding any lock of its own, and never waits. The waiter reads
// the count, then looks at what it waits for, under whatever locks those
// take, and, when none has changed, waits until the count is no longer the
// one it read. A change it missed rang the bell after the read, so the wait
// ends at once, and no ring is lost; a ring for a change it saw only wakes
// it once more for nothing. The wait itself takes no lock, so the waiter
// holds none while it waits.
//
// Since the count wraps around, a waiter would miss rings only if 2³²
// came between its read and its wait, which no waiter that looks at a few
// things in between ever sees.

#ifndef UMBRA_CORE_BELL_H_
#define UMBRA_CORE_BELL_H_

#include <atomic>
#include <cstdint>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core {

// A count of changes that wakes the threads waiting past it. Thread-safe,
// and lock-free: ringing and reading never block.
class Bell {
 public:
  Bell() = default;
  Bell(const Bell&) = delete;
  Bell& operator=(const Bell&) = delete;
  Bell(Bell&&) = delete;
  Bell& operator=(Bell&&) = delete;
  ~Bell() = default;

  // The count, read before a waiter looks at what it waits for, to be
  // handed to AwaitRingAfter. Its value means nothing but its change.
  [[nodiscard]] std::uint32_t rings() const {
    return count_.load(std::memory_order_acquire);
  }

  // Rings: counts one change, made before the call, and wakes every thread
  // waiting.
  void Ring() {
    count_.fetch_add(1, std::memory_order_acq_rel);
    count_.notify_all();
  }

  // Waits until the count is no longer `seen`, a count rings() gave: at
  // once when the bell has rung since. The changes rung before it returns
  // are seen by the caller from then on.
  void AwaitRingAfter(std::uint32_t seen) const {
    count_.wait(seen, std::memory_order_acquire);
  }

 private:
  // The rings so far, wrapping around: 32 bits, the width the platform's
  // own wait (a futex on Linux) takes.
  std::atomic<std::uint32_t> count_{0};
};

}  // namespace umbra::core

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CORE_BELL_H_
