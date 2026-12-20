// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The trace of the batches of passes that one device renders of a render
// product. It records where each batch began and how long it took. The
// device records it in its own memory while it renders. The host reads it
// once the device returns, for the trace the render pass writes and for the
// time of the render (docs/adr/0023-phases-are-timed-and-reported.md).
//
// Traced or not, the log also counts the batches, their passes and their
// time. It counts the time the device waited for passes its feed did not
// have yet, too, the samples it dropped as not finite
// (include/umbra/render/backend/integrator/pixel_sums.h), and the rays it
// traced (include/umbra/contract/pass/ray_counts.h). A render node reports
// all but the rays to its coordinator node for each device
// (include/umbra/network/protocol/render_node_figures.h). See
// include/umbra/contract/pass/pass_counter.h for sample passes and the batches
// devices take them in.

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/ray_counts.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// One batch of passes a device rendered, as the device recorded it. A trace
// of the render lists these records once the render returns.
struct BatchRecord {
  // The batch's first pass.
  base::quantity::PassIndex first;
  // The number of passes in the batch.
  base::quantity::PassCount passes;
  // The batch's time on the device's thread, from taking the batch to the
  // end of its render. It includes a copy of the film that a copy request
  // asked for after the batch.
  std::chrono::steady_clock::duration time{};
};

// The batches one device renders of a product. The log records them into
// records allocated before the first batch, in the device's own memory. A
// batch holds at least one pass, so a device renders at most one batch per
// pass. So a log as large as the product's samples per pixel never fills.
//
// The host sizes the log. The device allocates its records as
// PassCounter::ForEachBatch starts, on the thread that drives the device.
// On a CPU device, that thread runs in the device's arena. So the records
// lie on the device's NUMA node
// (docs/adr/0013-devices-render-from-their-own-memory.md).
//
// Recording a batch is a few adds and a store into the records. The host
// reads them once the device returns
// (docs/adr/0023-phases-are-timed-and-reported.md). The loop reads the
// clock for each batch, recorded or not, to size the next batch
// (include/umbra/contract/pass/batch_size.h).
//
// A log of no capacity keeps no record, for a render nobody traces. A log
// smaller than the batches keeps the first ones. Both still count every
// batch, its passes and its time.
class BatchLog {
 public:
  // A log that keeps no record, only its counts.
  BatchLog() = default;
  // A log of room for `capacity` batches, which Allocate allocates.
  explicit BatchLog(base::quantity::BatchCount capacity)
      : capacity_(capacity) {}

  // Allocates and first touches the records on the calling thread, once,
  // before the device's first batch. What a thread first touches lies in
  // the memory the thread is bound to. Does nothing once the records are
  // allocated, or for a log of no capacity.
  void Allocate() {
    if (records_.size() < capacity_.Value()) {
      records_.resize(capacity_.Value());
    }
  }

  // Counts `record`, and keeps it after those already kept. A log that is
  // full, or not allocated yet, only counts it.
  void Record(const BatchRecord& record) [[clang::nonblocking]] {
    batches_ += base::quantity::BatchCount(1);
    passes_ += record.passes;
    time_ += record.time;
    if (count_.Value() < records_.size()) {
      std::span(records_).subspan(count_.Value(), 1).front() = record;
      count_ += base::quantity::BatchCount(1);
    }
  }

  // The batches the log kept, in the order the device rendered them.
  [[nodiscard]] std::span<const BatchRecord> records() const
      UMBRA_LIFETIMEBOUND {
    return std::span(records_).first(count_.Value());
  }

  // Adds `wait` to the time the device waited for passes while its feed was
  // empty (PassFeed::TakeOrIdle).
  // The wait ends on the device's WaitClock too, when CountWaitsIn gave
  // one.
  void Waited(std::chrono::steady_clock::duration wait) {
    waited_ += wait;
    if (clock_ != nullptr) {
      clock_->Ended(wait);
    }
  }

  // Says that the device began to wait for passes at `start`. The device's
  // WaitClock, when CountWaitsIn gave one, counts the wait as it goes,
  // until Waited ends it.
  void WaitBegan(std::chrono::steady_clock::time_point start) {
    if (clock_ != nullptr) {
      clock_->Began(start);
    }
  }

  // Adds each wait from now on to `clock` too, which outlives the log. The
  // live progress reads the device's waits from it while it renders.
  void CountWaitsIn(
      base::machine::WaitClock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS) {
    clock_ = &clock;
  }

  // Adds `samples` to the samples the device dropped as not finite.
  void Dropped(base::quantity::SampleTotal samples) [[clang::nonblocking]] {
    dropped_ += samples;
  }

  // Adds `rays` to the rays the device traced.
  void Traced(const RayCounts& rays) [[clang::nonblocking]] { rays_ += rays; }

  // The batches the device rendered of the product, kept or not.
  [[nodiscard]] base::quantity::BatchCount batches() const { return batches_; }

  // The time of those batches, summed. Each batch's time is as
  // BatchRecord::time says.
  [[nodiscard]] std::chrono::steady_clock::duration time() const {
    return time_;
  }

  // The passes the device rendered of the product, every batch counted.
  [[nodiscard]] base::quantity::PassCount passes() const { return passes_; }

  // The samples the device dropped of the product, as not finite. Each was
  // one pass of one pixel.
  [[nodiscard]] base::quantity::SampleTotal dropped() const { return dropped_; }

  // The rays the device traced for the product, by kind.
  [[nodiscard]] const RayCounts& rays() const UMBRA_LIFETIMEBOUND {
    return rays_;
  }

  // The time the device waited for passes of the product. On a render node,
  // the device waits for blocks from the coordinator node, or for the product's
  // end. None on a counter of its own, which never waits.
  [[nodiscard]] std::chrono::steady_clock::duration waited() const {
    return waited_;
  }

 private:
  // The batches the log has room for: at most the product's samples per
  // pixel.
  base::quantity::BatchCount capacity_;
  // Every record the log has room for. Empty until Allocate.
  std::vector<BatchRecord> records_;
  // How many of `records_` are kept.
  base::quantity::BatchCount count_;
  // See batches().
  base::quantity::BatchCount batches_;
  // See time().
  std::chrono::steady_clock::duration time_{};
  // See passes().
  base::quantity::PassCount passes_;
  // See waited().
  std::chrono::steady_clock::duration waited_{};
  // See dropped().
  base::quantity::SampleTotal dropped_;
  // See rays().
  RayCounts rays_;
  // The device's clock of waits, or null for none.
  base::machine::WaitClock* UMBRA_NULLABLE clock_ = nullptr;
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
