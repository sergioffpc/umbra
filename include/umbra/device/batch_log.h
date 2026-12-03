// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The trace of the batches of passes one device renders of a render
// product: where each began and how long it took, recorded in the device's
// own memory while it renders, and read by the host once the device has
// returned, for the trace the render pass writes and the time of the render
// (docs/adr/0023-phases-are-timed-and-reported.md). Traced or not, it also
// counts the passes the device rendered and the time it waited for passes
// its feed did not have yet, which a render node reports to its
// coordinator for each device (include/umbra/remote/render_node_figures.h). See
// include/umbra/device/pass_counter.h for sample passes and the batches
// devices take them in.

#ifndef UMBRA_DEVICE_BATCH_LOG_H_
#define UMBRA_DEVICE_BATCH_LOG_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// One batch of passes a device rendered, as it recorded it: what a trace
// of the render lists once the render has returned.
struct BatchRecord {
  // The number of its first pass.
  std::uint32_t first = 0;
  // Its passes.
  std::uint32_t passes = 0;
  // Its time on the device's thread: from taking it to the end of its
  // render, the copy of its film a copy request asked for after it
  // included.
  std::chrono::steady_clock::duration time{};
};

// The batches one device renders of a product, recorded into records
// allocated before its first batch, in the device's own memory: a device
// renders at most one batch per pass, since a batch holds at least one, so
// a log as large as the product's samples per pixel never fills. The host
// sizes the log; the device allocates its records, as PassCounter::
// ForEachBatch starts, on the thread that drives it, which on a CPU device
// runs in its arena, so the records lie on its NUMA node
// (docs/adr/0013-devices-render-from-their-own-memory.md). Recording a
// batch is two reads of the clock and a store into those records, which the
// host reads once the device has returned
// (docs/adr/0023-phases-are-timed-and-reported.md); a log of no capacity
// records nothing and reads no clock, for a render nobody traces. A log
// smaller than that keeps the first batches, and still sums the time of
// every batch: what a host that needs only the render's time sizes, when the
// samples per pixel are not its own to trust.
class BatchLog {
 public:
  // A log that records nothing.
  BatchLog() = default;
  // A log of room for `capacity` batches, which Allocate allocates.
  explicit BatchLog(std::size_t capacity) : capacity_(capacity) {}

  // Whether it records the batches: whether it has room for any.
  [[nodiscard]] bool IsRecording() const [[clang::nonblocking]] {
    return capacity_ > 0;
  }

  // Allocates and first touches its records on the calling thread, once,
  // before the device's first batch: what the thread first touches lies in
  // the memory the thread is bound to. Does nothing once they are
  // allocated, or for a log that records nothing.
  void Allocate() {
    if (records_.size() < capacity_) {
      records_.resize(capacity_);
    }
  }

  // Keeps `record` after those already kept; drops it once full, or before
  // Allocate. Its time counts into time() either way.
  void Record(const BatchRecord& record) [[clang::nonblocking]] {
    time_ += record.time;
    if (count_ < records_.size()) {
      std::span(records_).subspan(count_, 1).front() = record;
      ++count_;
    }
  }

  // The batches recorded, in the order the device rendered them.
  [[nodiscard]] std::span<const BatchRecord> records() const
      UMBRA_LIFETIMEBOUND {
    return std::span(records_).first(count_);
  }

  // The time of every batch recorded, those dropped once full included.
  [[nodiscard]] std::chrono::steady_clock::duration time() const {
    return time_;
  }

  // Counts `passes` more rendered, whether it records or not: an add, no
  // clock.
  void Count(std::uint32_t passes) [[clang::nonblocking]] { passes_ += passes; }

  // Adds `wait` to the time the device waited for passes, its feed empty
  // (PassFeed::TakeOrIdle), whether it records or not.
  void Waited(std::chrono::steady_clock::duration wait) { waited_ += wait; }

  // The passes the device rendered of the product, every batch counted.
  [[nodiscard]] std::uint64_t passes() const { return passes_; }

  // The time the device waited for passes of the product: on a render
  // node, for blocks to arrive, from the coordinator, or for the
  // product's end; none on a counter of its own, which never waits.
  [[nodiscard]] std::chrono::steady_clock::duration waited() const {
    return waited_;
  }

 private:
  // The batches it has room for: at most the product's samples per pixel.
  std::size_t capacity_ = 0;
  // Every record it has room for, empty until Allocate.
  std::vector<BatchRecord> records_;
  // How many of `records_` are kept.
  std::size_t count_ = 0;
  // See time().
  std::chrono::steady_clock::duration time_{};
  // See passes().
  std::uint64_t passes_ = 0;
  // See waited().
  std::chrono::steady_clock::duration waited_{};
};

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_BATCH_LOG_H_
