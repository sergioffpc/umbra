// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The counter from which every device takes a render product's sample
// passes, and the feeds that stand in for it on a render node
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). This
// file owns the theory of sample passes. See
// include/umbra/device/pipeline/device.h for devices and frames.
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
// they shrink near the end. So no device keeps the others waiting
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
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/batch_size.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// What a device does before its feed waits for a block. See
// PassFeed::TakeOrIdle.
class FeedIdle {
 public:
  FeedIdle() = default;
  FeedIdle(const FeedIdle&) = delete;
  FeedIdle& operator=(const FeedIdle&) = delete;
  FeedIdle(FeedIdle&&) = delete;
  FeedIdle& operator=(FeedIdle&&) = delete;
  virtual ~FeedIdle() = default;

  // Hands over what the device film holds. The device has no pass at hand
  // and is about to wait for one. Runs on the device's thread, between two
  // batches.
  virtual void BeforeWait() = 0;
};

// Where a render node's devices take passes, in place of the counter's own
// atomic (docs/adr/0035-only-the-render-node-renders.md). The coordinator node
// counts the product's passes itself. It hands the render node blocks of
// passes over the network. A block is a range of consecutive passes, and
// blocks come in no order. So a feed hands its devices batches from the
// block it holds. It waits for the next block when none is at hand.
//
// A feed that waits for a block holds up the device that waits on it. The
// passes that device rendered since its last hand-over wait too. On a
// render node, the film that sends them goes out only after a batch
// (include/umbra/contract/film/host_film.h). So before a feed waits, it has the
// device hand its film over (FeedIdle). The hand-over runs on the device's
// own thread, the only thread that may read the device film.
class PassFeed {
 public:
  PassFeed() = default;
  PassFeed(const PassFeed&) = delete;
  PassFeed& operator=(const PassFeed&) = delete;
  PassFeed(PassFeed&&) = delete;
  PassFeed& operator=(PassFeed&&) = delete;
  virtual ~PassFeed() = default;

  // Takes the next `size` consecutive passes. Gives fewer at the end of a
  // block, and none once the product has no pass left for this feed. It may
  // wait for a block to arrive, between two batches, outside the hot path.
  // Callable from any thread: no two calls return the same pass.
  [[nodiscard]] virtual film::PassBatch Take(std::uint32_t size) = 0;

  // Takes as Take does. Before each wait for a block, it calls `idle` on the
  // calling thread, with no lock held, then looks again. A feed that never
  // waits just calls Take.
  [[nodiscard]] virtual film::PassBatch TakeOrIdle(std::uint32_t size,
                                                   FeedIdle& /*idle*/) {
    return Take(size);
  }

  // Whether no pass will ever come from the feed again, once a Take gave
  // none. A render node's feed may give none for now, and give passes later
  // (include/umbra/contract/pass/blocks.h). Its device renders another product
  // meanwhile. A feed that never gives none for now is over once a Take
  // gave none.
  [[nodiscard]] virtual bool IsOver() const { return true; }

  // The passes the feed holds, which Takes would give at once. 0 for a feed
  // that does not say.
  [[nodiscard]] virtual std::uint32_t AtHand() const { return 0; }

  // Whether the feed holds any pass at hand.
  [[nodiscard]] bool HasAtHand() const { return AtHand() > 0; }

  // Says that the counter this feed feeds is stopped. A Take that waits
  // stops waiting, and gives nothing. Callable from any thread. A feed that
  // never waits ignores it.
  virtual void OnCounterStopped() {}

  // Says that a device rendered `batch`, taken from this feed, into its
  // film. On a render node, the heartbeats count these passes as finished
  // (include/umbra/network/protocol/protocol.h). Called from the device's
  // thread, between two batches. A feed that counts nothing ignores it.
  virtual void Rendered(film::PassBatch /*batch*/) {}
};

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
      std::uint32_t samples_per_pixel,
      base::diagnostic::ProgressPhase* UMBRA_NULLABLE progress = nullptr);
  // The counter of a product of `samples_per_pixel` passes, at least 1.
  // The checkpoint holds the passes `held` already. The counter hands out
  // only the others, and counts `held` into `progress`, if any, at once. It
  // allocates, as the product starts.
  PassCounter(std::uint32_t samples_per_pixel, const film::PassRanges& held,
              base::diagnostic::ProgressPhase* UMBRA_NULLABLE progress);
  // The counter of a render node's devices. ForEachBatch takes its batches
  // from `feed`, which outlives the counter. The counter's own count of
  // `samples_per_pixel` passes stays untaken.
  PassCounter(std::uint32_t samples_per_pixel,
              PassFeed& feed UMBRA_LIFETIME_CAPTURE_BY_THIS);

  // The number of passes: the product's samples per pixel.
  [[nodiscard]] std::uint32_t count() const { return count_; }

  // The passes taken, at most count(). It may grow while it is read, as
  // other threads take passes.
  [[nodiscard]] std::uint32_t taken() const;

  // Takes the next `size` passes. Gives fewer at the end, and none once
  // every pass is taken. Callable from any thread: no two calls return the
  // same pass.
  [[nodiscard]] film::PassBatch Take(std::uint32_t size)
      [[clang::nonblocking]] {
    // A stopped counter hands out nothing. The devices finish the batch
    // they hold, and take no other.
    if (stopped_.load(std::memory_order_relaxed)) {
      return {.first = count_, .end = count_};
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
    UMBRA_DEBUG_ASSERT(count_ <= film::kMostSamplesCounted,
                       "a device and the coordinator node plan their films "
                       "before any pass is taken, and PlanFilm refuses more "
                       "samples per pixel than a film counts");
    const std::uint32_t next = next_.load(std::memory_order_relaxed);
    if (next >= count_) {
      return {.first = count_, .end = count_};
    }
    const std::uint32_t batch = std::min(size, count_ - next);
    const std::uint32_t first =
        next_.fetch_add(batch, std::memory_order_relaxed);
    if (first >= count_) {
      return {.first = count_, .end = count_};
    }
    return {
        .first = first,
        .end = first + std::min(batch, count_ - first),
    };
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
    progress.Add(held_);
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

  // Whether Stop was called.
  [[nodiscard]] bool IsStopped() const [[clang::nonblocking]] {
    return stopped_.load(std::memory_order_relaxed);
  }

  // The loop every device renders a product with. It runs on the thread
  // that drives the device, in the device's own memory, with a BatchSize of
  // its own:
  //
  // 1. Allocates `log`'s records.
  // 2. Takes a batch as large as `size` says, from the feed when there is
  //    one. Stops when no pass is left.
  // 3. Has `render` render the batch, a PassBatch, into a
  //    std::expected<void, E>. Returns the first failure.
  // 4. Gives the batch's time to `size`, records it into `log`, and counts
  //    it into the progress.
  // 5. Tells the feed, if any, that the batch is rendered
  //    (PassFeed::Rendered). Then goes back to step 2.
  template <typename Render>
  [[nodiscard]] std::invoke_result_t<const Render&, film::PassBatch>
  ForEachBatch(BatchSize size, BatchLog& log, const Render& render) {
    using Result = std::invoke_result_t<const Render&, film::PassBatch>;
    return ForEachBatch(size, log, render, [] { return Result(); });
  }

  // ForEachBatch with `idle` as well. `idle` is a callable that returns what
  // `render` returns. It runs before the feed, if any, waits for a block
  // (FeedIdle), and hands over the device film. Its failure stops the loop,
  // as a batch's failure does.
  template <typename Render, typename Idle>
  [[nodiscard]] std::invoke_result_t<const Render&, film::PassBatch>
  ForEachBatch(BatchSize size, BatchLog& log, const Render& render,
               const Idle& idle) {
    using Result = std::invoke_result_t<const Render&, film::PassBatch>;
    log.Allocate();
    const Taking taking(devices_);
    IdleCall<Result, Idle> waiting(idle, log);
    for (film::PassBatch batch = NextTimed(size.Next(Shared()), waiting, log);
         !batch.IsEmpty();
         batch = NextTimed(size.Next(Shared()), waiting, log)) {
      if (!waiting.result().has_value()) {
        return waiting.result();
      }
      const auto start = std::chrono::steady_clock::now();
      if (auto rendered = render(batch); !rendered.has_value()) {
        return rendered;
      }
      const auto time = std::chrono::steady_clock::now() - start;
      size.Rendered(batch.size(), time);
      log.Record({.first = batch.first, .passes = batch.size(), .time = time});
      if (progress_ != nullptr) {
        progress_->Add(batch.size());
      }
      if (feed_ != nullptr) {
        feed_->Rendered(batch);
      }
    }
    return waiting.result();
  }

 private:
  // Counts a device into the counter's devices_ while its ForEachBatch
  // runs.
  class Taking {
   public:
    explicit Taking(std::atomic<std::uint32_t>& devices UMBRA_LIFETIMEBOUND)
        : devices_(&devices) {
      // Relaxed, as the rest of the count: it sizes batches, and publishes
      // nothing.
      devices.fetch_add(1, std::memory_order_relaxed);
    }
    Taking(const Taking&) = delete;
    Taking& operator=(const Taking&) = delete;
    Taking(Taking&&) = delete;
    Taking& operator=(Taking&&) = delete;
    ~Taking() { devices_->fetch_sub(1, std::memory_order_relaxed); }

   private:
    std::atomic<std::uint32_t>* devices_;
  };

  // What the devices share now: the passes at hand, and the devices in
  // ForEachBatch. The passes at hand are the feed's, when there is a feed.
  // Both values may change as they are read. That makes a batch a little
  // larger or smaller, never wrong: the Take that follows cuts it. A
  // resumed counter with gaps counts the held passes among those left.
  [[nodiscard]] SharedPasses Shared() const {
    return {
        .left = feed_ != nullptr ? feed_->AtHand() : count_ - taken(),
        .devices = devices_.load(std::memory_order_relaxed),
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

  // Next, and adds to `log` the time the feed waited for the batch, if it
  // waited.
  template <typename Result, typename Idle>
  [[nodiscard]] film::PassBatch NextTimed(std::uint32_t size,
                                          IdleCall<Result, Idle>& idle,
                                          BatchLog& log) {
    const film::PassBatch batch = Next(size, idle);
    if (const auto waited = idle.TakeWait();
        waited != std::chrono::steady_clock::duration{}) {
      log.Waited(waited);
    }
    return batch;
  }

  // The next batch of `size` passes. It comes from the feed when there is
  // one, which calls `idle` before it waits. Otherwise it comes from the
  // counter itself.
  [[nodiscard]] film::PassBatch Next(std::uint32_t size, FeedIdle& idle) {
    if (feed_ != nullptr) {
      return feed_->TakeOrIdle(size, idle);
    }
    return Take(size);
  }

  // The next `size` passes of a resumed counter with gaps. They come from
  // the missing range at or after next_, fewer at that range's end. None
  // come once no missing pass is left. next_ then becomes count_, so that
  // every pass reads as taken.
  [[nodiscard]] film::PassBatch TakeMissing(std::uint32_t size)
      [[clang::nonblocking]];

  // The next pass to take, on a cache line of its own. Every device's
  // thread writes it. The devices read count_, progress_ and feed_ with
  // every batch. If next_ shared their line, each of those reads would miss
  // the cache after every Take (false sharing).
  alignas(std::hardware_destructive_interference_size)
      std::atomic<std::uint32_t> next_{0};
  // The passes of the product. This field, progress_ and feed_ are only
  // read once the counter is made. So their cache line stays in every
  // device's cache.
  alignas(std::hardware_destructive_interference_size) std::uint32_t count_;
  // The passes a resumed counter hands out when they have gaps, sorted and
  // disjoint. Empty for every other counter, which takes its passes with
  // one add. Read-only once the counter is made.
  std::vector<film::PassBatch> missing_;
  // What ForEachBatch counts each batch into. Null when nothing shows
  // progress. Not owned: it outlives the counter.
  base::diagnostic::ProgressPhase* UMBRA_NULLABLE progress_ = nullptr;
  // The passes a resumed product's checkpoint holds, which SetProgress
  // counts. 0 for every other counter.
  std::uint32_t held_ = 0;
  // Where ForEachBatch takes its batches from on a render node. Null for a
  // counter whose devices take them from next_. Not owned.
  PassFeed* UMBRA_NULLABLE feed_ = nullptr;
  // The devices in ForEachBatch. Each device writes it only as it starts
  // and ends the product. So its line stays in every device's cache
  // meanwhile.
  std::atomic<std::uint32_t> devices_{0};
  // See Stop. Written once, when the run stops. So its line stays in every
  // device's cache until then.
  std::atomic<bool> stopped_{false};
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
