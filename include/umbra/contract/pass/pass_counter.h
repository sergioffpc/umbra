// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The counter from which every device takes a render product's sample
// passes (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).
// This file owns the theory of sample passes. See
// include/umbra/device/pipeline/device.h for devices and frames, and
// include/umbra/contract/pass/pass_feed.h for the feed that stands in for
// the counter on a render node.
//
// Sample passes. The devices that render one product work on different
// samples of every pixel. A sample pass is one sample of every pixel of the
// data window. Pass s draws sample s of each pixel's sequence
// (include/umbra/render/backend/sampler/sampler.h). So a pass computes the same
// values whichever device renders it.
//
// The counter. The devices take passes from one shared atomic counter,
// which holds the next pass to render:
//
// 1. A device takes a batch of consecutive passes with one fetch_add of the
//    batch's size.
// 2. The device renders the batch, then comes back for more.
// 3. The devices stop when the counter reaches the product's samples per
//    pixel. The counter cuts the last batch there. So the product renders
//    exactly the samples it asks for.
//
// The counter balances the load. A device twice as fast has rendered twice
// the passes when it comes back. So the devices finish within about one
// batch of each other.
//
// A batch spreads the one atomic operation over every pixel of several
// passes. So a device touches the counter once a batch, outside the hot
// path. So does everything else the devices share while a product renders:
// the counter's stop flag, the product's progress, a checkpoint's copy
// request, and the host film that a copy writes. Within a
// batch, a device reads only its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md).
//
// Each device takes batches that last about as long as every other
// device's. Their passes follow the time the device measures per pass, and
// they shrink near the end. A slower device leaves the last passes to the
// faster ones. So no device keeps the others waiting
// (include/umbra/contract/pass/batch_size.h).
//
// Every device renders a product with the loop PassCounter::ForEachBatch.
// The loop takes each batch from the counter and times it. That time sizes
// the next batch. The loop records the batch into the device's BatchLog
// (include/umbra/contract/pass/batch_log.h), and counts it into the product's
// progress.

#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/batch_size.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/takers.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// The passes of a render product, and the counter the devices take them
// from (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).
// The passes are numbered from 0 to the product's samples per pixel. The
// devices take them in batches, one atomic add a batch, until none is left.
// Each rendered batch counts into the product's progress. One counter
// serves one render product. The render pass makes it as the product
// starts, and gives it to every device. The counter takes no lock. A device
// that finds every pass taken is done with the product.
//
// On a render node, a PassFeed feeds the counter instead. The devices take
// their batches from the blocks the coordinator node hands out
// (include/umbra/contract/pass/pass_ledger.h).
//
// In a distributed render, the two halves of the counter serve two users:
//
// - The coordinator node's ledger takes blocks from the count (Take). It never
//   runs ForEachBatch.
// - A render node's devices run ForEachBatch over a feed. They never touch
//   the count.
//
// The halves stay one type for the devices' tests and benchmarks. These
// render a product with no render node and no coordinator node. Each device
// takes its batches from the count, through the same ForEachBatch that a
// render node's devices run. So the tests check and measure the loop of a
// real render. Split in two, each of them would need a feed in place of the
// count.
//
// A resumed run takes up a product from its checkpoint
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). The checkpoint's
// film holds some passes already. The counter hands out only the missing
// passes, in order:
//
// - After a suspend, the devices finished each batch they took. So the
//   missing passes are every pass from some pass on. The counter starts
//   there, and takes them with one add a batch, as any counter does.
// - After a crash, the periodic checkpoint missed the batches in progress.
//   So the missing passes have gaps. Each Take cuts its batch from the
//   missing range at the counter's next pass. It uses a compare-and-swap
//   in place of an add. So a batch never spans a pass the checkpoint holds,
//   and no pass is skipped.
class PassCounter {
 public:
  // The counter of `samples_per_pixel` passes, at least 1. Its devices count
  // the passes they render into `progress`, if any.
  explicit PassCounter(
      base::quantity::SampleCount samples_per_pixel,
      base::diagnostic::ProgressPhase* UMBRA_NULLABLE progress = nullptr);
  // The counter of a product of `samples_per_pixel` passes, at least 1.
  // The checkpoint holds the passes `held` already. The counter hands out
  // only the others, and counts `held` into `progress`, if any, at once. It
  // allocates, as the product starts.
  PassCounter(base::quantity::SampleCount samples_per_pixel,
              const film::PassRanges& held,
              base::diagnostic::ProgressPhase* UMBRA_NULLABLE progress);
  // The counter of a render node's devices. ForEachBatch takes its batches
  // from `feed`, which outlives the counter. The counter's own count of
  // `samples_per_pixel` passes stays untaken.
  PassCounter(base::quantity::SampleCount samples_per_pixel,
              PassFeed& feed UMBRA_LIFETIME_CAPTURE_BY_THIS);

  // The number of passes: one per sample of the product's samples per
  // pixel.
  [[nodiscard]] base::quantity::PassCount count() const { return count_; }

  // The passes taken, at most count(). It may grow while it is read, as
  // other threads take passes.
  [[nodiscard]] base::quantity::PassCount taken() const;

  // Takes the next `size` passes. Gives fewer at the end, and none once
  // every pass is taken. Callable from any thread: no two calls return the
  // same pass.
  [[nodiscard]] film::PassBatch Take(base::quantity::PassCount size)
      [[clang::nonblocking]] {
    // A stopped counter hands out nothing. The devices finish the batch
    // they hold, and take no other.
    if (stopped_.load(std::memory_order_relaxed)) {
      return None();
    }
    if (!missing_.empty()) {
      return TakeMissing(size);
    }
    // Relaxed: the counter only hands out pass numbers, and publishes no
    // data another thread reads. A call adds only while it reads a pass
    // left, and at most the passes left. So the counter goes past count()
    // only by what the calls that race for the last passes add, one batch
    // each. There are at most kMostSamplesCounted passes, 2²⁴. So 254 calls
    // at once fit 32 bits, whatever their batches. A machine makes one call
    // at a time per device.
    UMBRA_DEBUG_ASSERT(
        count_ <= base::quantity::PassesOf(film::kMostSamplesCounted),
        "a device and the coordinator node plan their films "
        "before any pass is taken, and PlanFilm refuses more "
        "samples per pixel than a film counts");
    // The atomic holds the next pass as its raw number, and the batch is
    // cut on raw numbers.
    const std::uint32_t count = count_.Value();
    const std::uint32_t next = next_.load(std::memory_order_relaxed);
    if (next >= count) {
      return None();
    }
    const std::uint32_t batch = std::min(size.Value(), count - next);
    const std::uint32_t first =
        next_.fetch_add(batch, std::memory_order_relaxed);
    if (first >= count) {
      return None();
    }
    return Batch(first, first + std::min(batch, count - first));
  }

  // Has the counter count its devices' passes into `progress`, which
  // outlives it. A resumed product's held passes count at once. It serves
  // a counter made before its product's phase. An example is a product that
  // starts on the first device to reach it, while another product's phase
  // shows its line. Called once, before any device takes a pass. The call
  // happens before every device's first Take, as std::call_once ensures.
  void SetProgress(base::diagnostic::ProgressPhase& progress
                       UMBRA_LIFETIME_CAPTURE_BY_THIS) {
    progress_ = &progress;
    progress.Add(held_.Value());
  }

  // Stops handing out passes, as a run that suspends or is cancelled asks
  // (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). Every device
  // finishes the batch it renders, and takes no other. The feed, if any,
  // is told, so a device that waits there stops waiting. Callable from any
  // thread, once or more.
  void Stop();

  // Whether ForEachBatch, once it returns, is done with the product for
  // good. Always true for a counter of its own. For a fed counter, the feed
  // says (PassFeed::IsOver).
  [[nodiscard]] bool IsOver() const {
    return feed_ == nullptr || feed_->IsOver();
  }

  // Whether the feed holds passes that ForEachBatch would take at once.
  // Never true for a counter of its own, whose devices take until none is
  // left.
  [[nodiscard]] bool HasAtHand() const {
    return feed_ != nullptr && feed_->HasAtHand();
  }

  // Whether the passes a device loses go back, to be handed out again. They
  // go back only through a feed that takes them back
  // (PassFeed::CanTakeBack). A counter of its own hands out no pass twice.
  [[nodiscard]] bool CanTakeBack() const {
    return feed_ != nullptr && feed_->CanTakeBack();
  }

  // Says that a device failed, and lost `lost`'s passes: it took them, and
  // no film of them reaches the host (film::FilmHandOff::Lost). The feed,
  // if any, is told (PassFeed::Lost). Called from the device's thread, as
  // its render fails.
  void Lose(const film::LostPasses& lost) {
    if (feed_ != nullptr && !lost.ranges.ranges().empty()) {
      feed_->Lost(lost);
    }
  }

  // Whether Stop was called.
  [[nodiscard]] bool IsStopped() const [[clang::nonblocking]] {
    return stopped_.load(std::memory_order_relaxed);
  }

  // The loop every device renders a product with. It runs on the thread
  // that drives the device, in the device's own memory, with the device's
  // own BatchSize, which lasts the run:
  //
  // 1. Allocates `log`'s records, and joins the devices that take the
  //    product's passes (Takers), with the time per pass `size` gives.
  // 2. Takes a batch as large as `size` says, from the feed when there is
  //    one. Stops when no pass is left.
  // 3. Has `render` render the batch, a PassBatch, into a
  //    std::expected<void, E>. Returns the first failure.
  // 4. Gives the batch's time to `size`, shows the new time per pass to the
  //    others, records the batch into `log`, and counts it into the
  //    progress. Tells the feed, if any (PassFeed::Rendered). Then goes back
  //    to step 2.
  //
  // When `size` gives no pass, the device steps aside, as when none is at
  // hand
  // (docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md).
  // It leaves a counter of its own. On a feed, it waits in
  // PassFeed::AwaitChange, then sizes its batch again.
  template <typename Render>
  [[nodiscard]] std::invoke_result_t<const Render&, film::PassBatch>
  ForEachBatch(BatchSize& size, BatchLog& log, const Render& render) {
    using Result = std::invoke_result_t<const Render&, film::PassBatch>;
    return ForEachBatch(size, log, render, [] { return Result(); });
  }

  // ForEachBatch with a copy of `size`, such as a fixed size.
  template <typename Render>
  [[nodiscard]] std::invoke_result_t<const Render&, film::PassBatch>
  ForEachBatch(const BatchSize& size, BatchLog& log, const Render& render) {
    BatchSize own = size;
    return ForEachBatch(own, log, render);
  }

  // ForEachBatch with `idle` as well. `idle` is a callable that returns what
  // `render` returns. It runs before the feed, if any, waits for a block
  // (FeedIdle), and hands over the device film. Its failure stops the loop,
  // as a batch's failure does. The batch the feed gives after that failure
  // goes back to the feed (Lose).
  template <typename Render, typename Idle>
  [[nodiscard]] std::invoke_result_t<const Render&, film::PassBatch>
  ForEachBatch(BatchSize& size, BatchLog& log, const Render& render,
               const Idle& idle) {
    using Result = std::invoke_result_t<const Render&, film::PassBatch>;
    log.Allocate();
    Taker taking(takers_, size.PassTime(), feed_);
    IdleCall<Result, Idle> waiting(idle, log);
    for (film::PassBatch batch = NextTimed(size, taking, waiting, log);
         !batch.IsEmpty(); batch = NextTimed(size, taking, waiting, log)) {
      if (!waiting.result().has_value()) {
        // The device failed to hand its film over, and renders no batch
        // since. So the batch taken after goes back, none of it finished.
        Lose({.ranges = film::PassRanges{batch}, .finished = {}});
        return waiting.result();
      }
      const auto start = std::chrono::steady_clock::now();
      if (auto rendered = render(batch); !rendered.has_value()) {
        return rendered;
      }
      const auto time = std::chrono::steady_clock::now() - start;
      size.Rendered(batch.size(), time);
      taking.Publish(size.PassTime());
      log.Record({.first = batch.first, .passes = batch.size(), .time = time});
      if (progress_ != nullptr) {
        progress_->Add(batch.size().Value());
      }
      if (feed_ != nullptr) {
        feed_->Rendered(batch);
      }
    }
    return waiting.result();
  }

  // ForEachBatch with `idle`, and a copy of `size` for this product alone.
  template <typename Render, typename Idle>
  [[nodiscard]] std::invoke_result_t<const Render&, film::PassBatch>
  ForEachBatch(const BatchSize& size, BatchLog& log, const Render& render,
               const Idle& idle) {
    BatchSize own = size;
    return ForEachBatch(own, log, render, idle);
  }

 private:
  // The batch of the passes numbered from `first` to before `end`. The
  // counter's atomic gives raw numbers, which become passes here.
  [[nodiscard]] static film::PassBatch Batch(std::uint32_t first,
                                             std::uint32_t end)
      [[clang::nonblocking]] {
    return {
        .first = base::quantity::PassIndex(first),
        .end = base::quantity::PassIndex(end),
    };
  }

  // The batch of no pass that a counter gives once none is left. It lies
  // past the product's last pass.
  [[nodiscard]] film::PassBatch None() const [[clang::nonblocking]] {
    return Batch(count_.Value(), count_.Value());
  }

  // What the devices share, as `taking` sees it: the passes at hand (the
  // feed's, with a feed), the devices that take, and the others' times.
  // They may change as they are read, which makes a batch a little off,
  // never wrong: the Take cuts it. A resumed counter with gaps counts the
  // held passes among those left.
  [[nodiscard]] SharedPasses Shared(const Taker& taking) const {
    return {
        .left = feed_ != nullptr ? feed_->AtHand() : count_ - taken(),
        .devices = takers_.count(),
        .others = taking.Others(),
    };
  }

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

  // Sized, and adds to `log` the time the device waited, if it waited.
  template <typename Result, typename Idle>
  [[nodiscard]] film::PassBatch NextTimed(const BatchSize& size, Taker& taking,
                                          IdleCall<Result, Idle>& idle,
                                          BatchLog& log) {
    const film::PassBatch batch = Sized(size, taking, idle);
    if (const auto waited = idle.TakeWait();
        waited != std::chrono::steady_clock::duration{}) {
      log.Waited(waited);
    }
    return batch;
  }

  // The next batch, as large as `size` says of what `taking` sees. A size
  // of no pass steps the device aside (ForEachBatch). No batch once the
  // device leaves, or its film failed to go.
  template <typename Result, typename Idle>
  [[nodiscard]] film::PassBatch Sized(const BatchSize& size, Taker& taking,
                                      IdleCall<Result, Idle>& idle) {
    while (true) {
      const SharedPasses shared = Shared(taking);
      if (const base::quantity::PassCount passes = size.Next(shared);
          passes > base::quantity::PassCount()) {
        return Next(passes, idle);
      }
      if (taking.StepAside() == Aside::kLast) {
        // The last device that takes is alone, with no other to wait for.
        const SharedPasses alone{
            .left = shared.left,
            .devices = base::quantity::DeviceCount(1),
            .others = {},
        };
        return Next(size.Next(alone), idle);
      }
      if (feed_ == nullptr ||
          feed_->AwaitChange(idle) == AfterRefusal::kLeave ||
          !idle.result().has_value()) {
        return None();
      }
      taking.StepBack(size.PassTime());
    }
  }

  // The next batch of `size` passes. It comes from the feed when there is
  // one, which calls `idle` before it waits. Otherwise it comes from the
  // counter itself.
  [[nodiscard]] film::PassBatch Next(base::quantity::PassCount size,
                                     FeedIdle& idle) {
    if (feed_ != nullptr) {
      return feed_->TakeOrIdle(size, idle);
    }
    return Take(size);
  }

  // The next `size` passes of a resumed counter with gaps. They come from
  // the missing range at or after next_, fewer at that range's end. None
  // come once no missing pass is left. next_ then becomes count_, so that
  // every pass reads as taken.
  [[nodiscard]] film::PassBatch TakeMissing(base::quantity::PassCount size)
      [[clang::nonblocking]];

  // The next pass to take, as its raw number, on a cache line of its own. Every
  // device's thread writes it. The devices read count_, progress_ and feed_
  // with every batch. If next_ shared their line, each of those reads would
  // miss the cache after every Take (false sharing).
  alignas(std::hardware_destructive_interference_size)
      std::atomic<std::uint32_t> next_{0};
  // The passes of the product. This field, progress_ and feed_ are only
  // read once the counter is made. So their cache line stays in every
  // device's cache.
  alignas(std::hardware_destructive_interference_size)
      base::quantity::PassCount count_;
  // The passes a resumed product's checkpoint holds, which SetProgress
  // counts. 0 for every other counter.
  base::quantity::PassCount held_;
  // What ForEachBatch counts each batch into. Null when nothing shows
  // progress. Not owned: it outlives the counter.
  base::diagnostic::ProgressPhase* UMBRA_NULLABLE progress_ = nullptr;
  // Where ForEachBatch takes its batches from on a render node. Null for a
  // counter whose devices take them from next_. Not owned.
  PassFeed* UMBRA_NULLABLE feed_ = nullptr;
  // The passes a resumed counter hands out when they have gaps, sorted and
  // disjoint. Empty for every other counter, which takes its passes with
  // one add. Read-only once the counter is made.
  std::vector<film::PassBatch> missing_;
  // See Stop. Written once, when the run stops. So its line stays in every
  // device's cache until then.
  std::atomic<bool> stopped_{false};
  // The devices in ForEachBatch, and their times per pass. Each device
  // writes its seat once a batch, and reads the others' once a batch. So
  // the seats that share a line with the fields above cost a miss a batch
  // at most.
  Takers takers_;
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
