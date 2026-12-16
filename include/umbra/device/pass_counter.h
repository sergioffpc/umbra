// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The counter every device takes a render product's sample passes from,
// and the feeds that stand in for it on a render node
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). This
// file owns the theory of sample passes; see include/umbra/device/device.h
// for devices and frames.
//
// The devices that render the same product work on different samples of every
// pixel. A sample pass is one sample of every pixel of the data window, and
// pass s draws sample s of each pixel's sequence (see
// include/umbra/sampling/sampler.h), so a pass computes the same whichever
// device renders it. The devices take passes from one shared atomic counter,
// the next pass to render: a device takes a batch of consecutive passes with
// one fetch_add of the batch's size, renders them, and comes back for more
// until the counter reaches the product's samples per pixel; the last batch is
// cut there, so the product renders exactly the samples it asks for. This
// balances the load: a device twice as fast has twice the passes rendered when
// it comes back, and the devices finish within about one batch of each other. A
// batch amortizes the one atomic operation over every pixel of several passes,
// so the counter is touched once per batch, outside the hot path. So is
// everything else the devices share while a product renders: the counter's stop
// flag, the product's progress, a checkpoint's copy request and the host's film
// a copy writes, each between two batches. Within a batch, a device reads only
// its own memory (docs/adr/0013-devices-render-from-their-own-memory.md). Each
// device takes batches that last about as long as every other's, their passes
// following the time it measures per pass, and shorter near the end, so that
// none keeps the others waiting (include/umbra/device/batch_size.h).
//
// The loop every device renders a product with, PassCounter::ForEachBatch,
// takes the batches from the counter, times each, which sizes the next one,
// records it into the device's BatchLog (see
// include/umbra/device/batch_log.h), and counts it into the product's progress.

#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <new>
#include <optional>
#include <type_traits>
#include <vector>

#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/batch_size.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/pass_ranges.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// What a device does before its feed waits for a block: see
// PassFeed::TakeOrIdle.
class FeedIdle {
 public:
  FeedIdle() = default;
  FeedIdle(const FeedIdle&) = delete;
  FeedIdle& operator=(const FeedIdle&) = delete;
  FeedIdle(FeedIdle&&) = delete;
  FeedIdle& operator=(FeedIdle&&) = delete;
  virtual ~FeedIdle() = default;

  // The device has no pass at hand and is about to wait for one: it hands
  // over what its film holds, on the device's thread, between two batches.
  virtual void BeforeWait() = 0;
};

// Where a counter's devices take passes from other than the counter's own
// atomic: on a render node, instead of it, the blocks of passes its
// coordinator hands it, from the coordinator's own count of the product's
// passes, over the network
// (docs/adr/0035-only-the-render-node-renders.md). A block is a range of
// consecutive passes, and blocks follow one another in no order, so a feed
// hands its devices batches from the block it holds, and waits for the next
// when none is at hand.
//
// A feed that waits for a block holds up the device that waits on it, and
// the passes that device rendered since it last handed its film over wait
// with it: on a render node, the film that would send them goes out only
// after a batch (include/umbra/device/host_film.h). So before it waits, a
// feed has the device hand its film over (FeedIdle), from the device's own
// thread, which alone may read the device's film.
class PassFeed {
 public:
  PassFeed() = default;
  PassFeed(const PassFeed&) = delete;
  PassFeed& operator=(const PassFeed&) = delete;
  PassFeed(PassFeed&&) = delete;
  PassFeed& operator=(PassFeed&&) = delete;
  virtual ~PassFeed() = default;

  // The next `size` consecutive passes, fewer at the end of a block, none
  // once the product has no pass left for this feed. It may wait for a
  // block to arrive, between two batches, outside the hot path. Callable
  // from any thread: no two calls return the same pass.
  [[nodiscard]] virtual PassBatch Take(std::uint32_t size) = 0;

  // Take, but before each wait for a block calls `idle`, on the calling
  // thread, with no lock held, then looks again. A feed that never waits
  // takes as Take does.
  [[nodiscard]] virtual PassBatch TakeOrIdle(std::uint32_t size,
                                             FeedIdle& /*idle*/) {
    return Take(size);
  }

  // Whether no pass will ever come from it again, once a Take gave none: a
  // render node's feed may give none for now, its device to render another
  // product meanwhile, and be given passes later (see
  // include/umbra/remote/blocks.h). A feed that never gives none for now
  // is over once a Take gave none.
  [[nodiscard]] virtual bool IsOver() const { return true; }

  // The passes it holds, which Takes would give at once; 0 for a feed that
  // does not say.
  [[nodiscard]] virtual std::uint32_t AtHand() const { return 0; }

  // Whether it holds any.
  [[nodiscard]] bool HasAtHand() const { return AtHand() > 0; }

  // The counter this feed feeds has been stopped: a Take that waits must stop
  // waiting, and give nothing. Callable from any thread. A feed that never
  // waits ignores it.
  virtual void OnCounterStopped() {}

  // A device has rendered `batch`, which it took from this feed, into its
  // film: on a render node, what its heartbeats count as finished
  // (include/umbra/remote/protocol.h). Called from the device's thread,
  // between two batches. A feed that counts nothing ignores it.
  virtual void Rendered(PassBatch /*batch*/) {}
};

// The passes of a render product, and the counter devices take them from
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md): the
// passes numbered from 0 to the product's samples per pixel, which devices
// take in batches, one atomic add per batch, until none is left, counting
// each batch into the product's progress once it is rendered. One counter
// serves one render product: the render pass makes it as the product
// starts and gives it to every device. It takes no lock, and a device that
// finds every pass taken is done with the product.
//
// On a render node, a counter is fed by a PassFeed instead, and its devices
// take their batches from the blocks the coordinator hands out
// (include/umbra/coordinator/pass_ledger.h).
//
// In a distributed render, its two halves serve two users: the
// coordinator's ledger takes blocks from its count (Take) and never runs
// ForEachBatch, while a render node's devices run ForEachBatch over a feed
// and never touch the count. They stay one type because the devices' tests
// and benchmarks render a product with no render node and no coordinator,
// each device taking its batches from the count through the same
// ForEachBatch a render node's devices run, so that what they check and
// measure is the loop of a real render; split in two, each of them would
// need a feed standing in for the count.
//
// A product a resumed run takes up from its checkpoint
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md) holds some of its
// passes already, in the checkpoint's film, and its counter hands out only
// the others, the missing ones, in order. When they are every pass from
// some pass on, as after a suspend, whose devices finished each batch they
// took, the counter starts there and takes them with one add per batch,
// as any counter does. When they have gaps, as after a crash, whose
// periodic checkpoint missed the batches the devices were rendering, each
// Take cuts its batch from the missing range at the counter's next pass,
// with a compare-and-swap instead of an add, so that a batch never spans a
// pass the checkpoint holds and no pass is skipped.
class PassCounter {
 public:
  // The counter of `samples_per_pixel` passes, at least 1, whose devices
  // count the passes they render into `progress`, if any.
  explicit PassCounter(std::uint32_t samples_per_pixel,
                       core::ProgressPhase* UMBRA_NULLABLE progress = nullptr);
  // The counter of a product of `samples_per_pixel` passes, at least 1,
  // whose passes `held`, its checkpoint's, are rendered already: it hands
  // out only the others, and counts `held` into `progress`, if any, at
  // once. It allocates, as the product starts.
  PassCounter(std::uint32_t samples_per_pixel, const PassRanges& held,
              core::ProgressPhase* UMBRA_NULLABLE progress);
  // The counter of a render node's devices, whose batches ForEachBatch takes
  // from `feed`, which outlives it, rather than from its own count of
  // `samples_per_pixel` passes, which then stays untaken.
  PassCounter(std::uint32_t samples_per_pixel,
              PassFeed& feed UMBRA_LIFETIME_CAPTURE_BY_THIS);

  // The number of passes: the product's samples per pixel.
  [[nodiscard]] std::uint32_t count() const { return count_; }

  // The passes taken: at most count(). It may grow while it is read, as
  // other threads take passes.
  [[nodiscard]] std::uint32_t taken() const;

  // Takes the next `size` passes, fewer at the end, none once every pass
  // is taken. Callable from any thread: no two calls return the same pass.
  [[nodiscard]] PassBatch Take(std::uint32_t size) [[clang::nonblocking]] {
    // A stopped counter hands out nothing: the devices finish the batch
    // they hold, and take no other.
    if (stopped_.load(std::memory_order_relaxed)) {
      return {.first = count_, .end = count_};
    }
    if (!missing_.empty()) {
      return TakeMissing(size);
    }
    // Relaxed: the counter only hands out pass numbers, and publishes no
    // data another thread reads. A call adds only while it reads a pass
    // left, and at most the passes left, so the counter goes past count()
    // only by what the calls racing for the last passes add, one batch
    // each. With at most kMostSamplesCounted passes, 2²⁴, 254 calls at
    // once fit 32 bits whatever their batches, and a machine has one per
    // device.
    UMBRA_DEBUG_ASSERT(count_ <= kMostSamplesCounted,
                       "a device and the coordinator plan the product's film "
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

  // Has the counter count the passes its devices render into `progress`,
  // which outlives it, the passes a resumed product holds already at once:
  // for a counter made before its product's phase, as when the product
  // starts on the first device to reach it, while another product's phase
  // shows its line. Called once, before any device takes a pass, with a
  // happens-before to every device's first Take, as a std::call_once gives.
  void SetProgress(
      core::ProgressPhase& progress UMBRA_LIFETIME_CAPTURE_BY_THIS) {
    progress_ = &progress;
    progress.Add(held_);
  }

  // Hands out no pass any more, as a run that suspends or is cancelled
  // asks (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md): every
  // device finishes the batch it renders and takes no other, and its feed,
  // if any, is told, so that a device waiting there stops waiting. Callable
  // from any thread, once or more.
  void Stop();

  // Whether ForEachBatch, having returned, is done with the product for
  // good: always for a counter of its own; for a fed one, as its feed says
  // (PassFeed::IsOver).
  [[nodiscard]] bool IsOver() const {
    return feed_ == nullptr || feed_->IsOver();
  }

  // Whether its feed holds passes ForEachBatch would take at once; never
  // for a counter of its own, whose devices take until none is left.
  [[nodiscard]] bool HasAtHand() const {
    return feed_ != nullptr && feed_->HasAtHand();
  }

  // Whether Stop was called.
  [[nodiscard]] bool IsStopped() const [[clang::nonblocking]] {
    return stopped_.load(std::memory_order_relaxed);
  }

  // Allocates `log`'s records, then takes batches as large as `size` says
  // until none is left, from its feed when it has one, and has `render`
  // render each, a PassBatch, into a std::expected<void, E>, then takes its
  // time into `size`, records it into `log`, counts it into the progress, and
  // tells the feed, if any, that it is rendered (PassFeed::Rendered): it
  // stops at the first batch `render` fails to render, and returns its
  // failure. It is the loop every device renders a product with, on the
  // thread that drives it, in the device's own memory, with a BatchSize of
  // its own.
  template <typename Render>
  [[nodiscard]] std::invoke_result_t<const Render&, PassBatch> ForEachBatch(
      BatchSize size, BatchLog& log, const Render& render) {
    using Result = std::invoke_result_t<const Render&, PassBatch>;
    return ForEachBatch(size, log, render, [] { return Result(); });
  }

  // ForEachBatch, which also has `idle`, a callable that returns what
  // `render` does, run before the feed, if any, waits for a block
  // (FeedIdle): it hands over the device's film. Its failure stops the loop
  // as a batch's does.
  template <typename Render, typename Idle>
  [[nodiscard]] std::invoke_result_t<const Render&, PassBatch> ForEachBatch(
      BatchSize size, BatchLog& log, const Render& render, const Idle& idle) {
    using Result = std::invoke_result_t<const Render&, PassBatch>;
    log.Allocate();
    const Taking taking(devices_);
    IdleCall<Result, Idle> waiting(idle);
    for (PassBatch batch = NextTimed(size.Next(Shared()), waiting, log);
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
  // Counts a device into a counter's devices_ for as long as its
  // ForEachBatch runs.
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

  // What the devices share now: the passes at hand, the feed's when there
  // is one, and the devices in ForEachBatch. Both may change as they are
  // read, which makes a batch a little larger or smaller, never wrong: the
  // Take that follows cuts it. A resumed counter with gaps counts the held
  // passes among those left.
  [[nodiscard]] SharedPasses Shared() const {
    return {
        .left = feed_ != nullptr ? feed_->AtHand() : count_ - taken(),
        .devices = devices_.load(std::memory_order_relaxed),
    };
  }

  // A FeedIdle that calls a copy of `Idle`, a callable that returns a
  // Result, and keeps its first failure; once one failed, it calls it no
  // more.
  template <typename Result, typename Idle>
  class IdleCall final : public FeedIdle {
   public:
    explicit IdleCall(const Idle& idle) : idle_(idle) {}

    void BeforeWait() override {
      if (result_.has_value()) {
        result_ = idle_();
      }
      // The wait starts once the film is handed over: the hand-over is
      // the device's work, not a wait.
      if (!wait_start_.has_value()) {
        wait_start_ = std::chrono::steady_clock::now();
      }
    }

    // Success, or the first failure.
    [[nodiscard]] const Result& result() const UMBRA_LIFETIMEBOUND {
      return result_;
    }

    // The time since the first BeforeWait after the last call, when the
    // feed waited since; zero otherwise. Reads the clock only after a wait.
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
    Result result_;
    // When the feed began to wait, since the last TakeWait; none when it
    // has not.
    std::optional<std::chrono::steady_clock::time_point> wait_start_;
  };

  // Next, the time the feed waited for it, if it did, added to `log`.
  template <typename Result, typename Idle>
  [[nodiscard]] PassBatch NextTimed(std::uint32_t size,
                                    IdleCall<Result, Idle>& idle,
                                    BatchLog& log) {
    const PassBatch batch = Next(size, idle);
    if (const auto waited = idle.TakeWait();
        waited != std::chrono::steady_clock::duration{}) {
      log.Waited(waited);
    }
    return batch;
  }

  // The next batch of `size` passes, from the feed when there is one,
  // calling `idle` before it waits, else from the counter itself.
  [[nodiscard]] PassBatch Next(std::uint32_t size, FeedIdle& idle) {
    if (feed_ != nullptr) {
      return feed_->TakeOrIdle(size, idle);
    }
    return Take(size);
  }

  // The next `size` passes of a resumed counter with gaps: from the missing
  // range at or after next_, fewer at that range's end, none once no
  // missing pass is left, next_ then set to count_ so that every pass reads
  // as taken.
  [[nodiscard]] PassBatch TakeMissing(std::uint32_t size)
      [[clang::nonblocking]];

  // The next pass to take, on a cache line of its own: every device's
  // thread writes it, and sharing its line with count_, progress_ and
  // feed_, which the devices read with every batch, would make each of
  // those reads miss the cache after every Take (false sharing).
  alignas(std::hardware_destructive_interference_size)
      std::atomic<std::uint32_t> next_{0};
  // The passes of the product; with progress_ and feed_, only read once
  // the counter is made, so their cache line stays in every device's
  // cache.
  alignas(std::hardware_destructive_interference_size) std::uint32_t count_;
  // The passes a resumed counter hands out, sorted and disjoint, when they
  // have gaps; empty for every other counter, which takes its passes with
  // one add. Read-only once the counter is made.
  std::vector<PassBatch> missing_;
  // What ForEachBatch counts each batch into; null when nothing shows
  // progress. Not owned: it outlives the counter.
  core::ProgressPhase* UMBRA_NULLABLE progress_ = nullptr;
  // The passes a resumed product's checkpoint holds, which SetProgress
  // counts; 0 for every other counter.
  std::uint32_t held_ = 0;
  // Where ForEachBatch takes its batches from on a render node; null for a
  // counter whose devices take them from next_. Not owned.
  PassFeed* UMBRA_NULLABLE feed_ = nullptr;
  // The devices in ForEachBatch: written as each starts and ends with the
  // product only, so its line stays in every device's cache meanwhile.
  std::atomic<std::uint32_t> devices_{0};
  // See Stop. Written once, when the run stops, so its line stays in every
  // device's cache until then.
  std::atomic<bool> stopped_{false};
};

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END
