// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The counter every device takes a render product's sample passes from,
// and the feeds that stand in for it on a worker of a distributed render or
// follow it on a coordinator
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). This
// file owns the theory of sample passes; see include/umbra/device/device.h
// for devices and frames.
//
// The devices that render the same product work on different samples of
// every pixel. A sample pass is one sample of every
// pixel of the data window, and pass s draws sample s of each pixel's
// sequence (see include/umbra/device/sampler.h), so a pass computes the
// same whichever device renders it. The devices take passes from one shared
// atomic counter, the next pass to render: a device takes a batch of
// consecutive passes with one fetch_add of the batch's size, renders them,
// and comes back for more until the counter reaches the product's samples
// per pixel; the last batch is cut there, so the product renders exactly
// the samples it asks for. This balances the load without measuring
// anything: a device twice as fast comes back twice as often, and so renders
// twice the passes, and the devices finish within about one batch of each
// other. A batch amortises the one atomic operation over every pixel of
// several passes, so the counter is touched once per batch, outside the hot
// path. So is everything else the devices share while a product renders:
// the counter's stop flag, the product's progress, a checkpoint's copy
// request and the host's film a copy writes, each between two batches.
// Within a batch, a device reads only its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md).
// Each kind of device takes batches of its own size, large enough to fill
// its hardware.
//
// The loop every device renders a product with, PassCounter::ForEachBatch,
// takes the batches from the counter, records each into the device's
// BatchLog when a trace asks for it (see include/umbra/device/batch_log.h),
// and counts it into the product's progress. Traced or not, the log counts
// the passes, and the time a feed kept the device waiting.

#ifndef UMBRA_DEVICE_PASS_COUNTER_H_
#define UMBRA_DEVICE_PASS_COUNTER_H_

#include <atomic>
#include <chrono>
#include <concepts>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <type_traits>
#include <vector>

#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/film.h"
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
// atomic: on a worker, instead of it, the blocks of passes its coordinator
// hands it, from the coordinator's own counter, over the network
// (docs/adr/0022-remote-devices-are-reached-over-tcp.md); on a coordinator,
// after it, once its own passes are all taken, those its workers returned
// (include/umbra/remote/returned_passes.h). A block is a range of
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

  // The counter this feed follows (PassCounter::ContinueWith), or feeds,
  // has been stopped: a Take that waits must stop waiting, and give
  // nothing. Callable from any thread. A feed that never waits ignores it.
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
// On a worker, a counter is fed by a PassFeed instead, and its devices take
// their batches from the blocks of the coordinator's counter. On a
// coordinator, a PassFeed may follow the counter, which its devices take
// from once every pass is taken: the passes its workers return unrendered
// as they leave, which the coordinator's side keeps beside the counter
// (include/umbra/remote/returned_passes.h).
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
  // The counter of a worker's devices, whose batches ForEachBatch takes
  // from `feed`, which outlives it, rather than from its own count of
  // `samples_per_pixel` passes, which then stays untaken.
  PassCounter(std::uint32_t samples_per_pixel,
              PassFeed& feed UMBRA_LIFETIME_CAPTURE_BY_THIS);

  // The number of passes: the product's samples per pixel.
  [[nodiscard]] std::uint32_t count() const { return count_; }

  // Whether its devices take their batches from a feed rather than from
  // its own count: on a worker or a render node.
  [[nodiscard]] bool IsFed() const { return feed_ != nullptr; }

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
    // data another thread reads. Once it passes count(), later calls keep
    // adding to it and get nothing; 64 bits keep it from wrapping around.
    const std::uint64_t first =
        next_.fetch_add(size, std::memory_order_relaxed);
    if (first >= count_) {
      return {.first = count_, .end = count_};
    }
    const std::uint64_t end = first + size;
    return {
        .first = static_cast<std::uint32_t>(first),
        .end = end < count_ ? static_cast<std::uint32_t>(end) : count_,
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

  // Counts `passes` that a worker rendered into the progress, if any: the
  // coordinator counts a worker's passes as the worker reports them, since
  // its devices take no batch from this counter.
  void Count(std::uint64_t passes) {
    if (progress_ != nullptr) {
      progress_->Add(passes);
    }
  }

  // Takes `passes` that Count counted back off the progress, if any: those
  // of a worker lost before its film holding them arrived, which render
  // again and are counted again, so that the progress counts each pass
  // once.
  void Uncount(std::uint64_t passes) {
    if (progress_ != nullptr) {
      progress_->Remove(passes);
    }
  }

  // Hands out no pass any more, as a run that suspends or is cancelled
  // asks (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md): every
  // device finishes the batch it renders and takes no other, and its feed,
  // or what follows the counter, if anything, is told, so that a device
  // waiting there stops waiting. Callable from any thread, once or more.
  void Stop();

  // Whether Stop was called.
  [[nodiscard]] bool IsStopped() const [[clang::nonblocking]] {
    return stopped_.load(std::memory_order_relaxed);
  }

  // Has ForEachBatch take its batches, once every pass of the counter is
  // taken, from `rest`, never null, which the counter keeps for as long as
  // it lives, and gives it back to whoever made it: on a coordinator, the
  // passes its workers return. A device may take from `rest` until it has
  // left the product, which may be after whoever made `rest` is done with
  // it; kept by the counter, `rest` is there for every device's last look
  // and gone with the product. Callable once, from any thread, while the
  // devices take their batches, as long as only devices have taken passes
  // so far: a device that then finds every pass taken without seeing `rest`
  // found them all rendered by devices, and none can come back to `rest`.
  template <std::derived_from<PassFeed> Feed>
  Feed& ContinueWith(std::unique_ptr<Feed> rest) UMBRA_LIFETIMEBOUND {
    Feed* const feed = rest.release();
    Keep(std::unique_ptr<PassFeed>(feed));
    return *feed;
  }

  // Allocates `log`'s records, then takes batches of `size` passes until
  // none is left, from its feed when it has one, and has `render` render
  // each, a PassBatch, into a std::expected<void, E>, then records it into
  // `log`, when it records, counts it into the progress, and tells the
  // feed, if any, that it is rendered (PassFeed::Rendered): it stops at
  // the first batch `render` fails to render, and returns its failure. It is
  // the loop every device renders a product with, on the thread that drives
  // it, in the device's own memory; `size` is that kind of device's batch
  // size.
  template <typename Render>
  [[nodiscard]] std::invoke_result_t<const Render&, PassBatch> ForEachBatch(
      std::uint32_t size, BatchLog& log, const Render& render) {
    using Result = std::invoke_result_t<const Render&, PassBatch>;
    return ForEachBatch(size, log, render, [] { return Result(); });
  }

  // ForEachBatch, which also has `idle`, a callable that returns what
  // `render` does, run before the feed, if any, waits for a block
  // (FeedIdle): it hands over the device's film. Its failure stops the loop
  // as a batch's does.
  template <typename Render, typename Idle>
  [[nodiscard]] std::invoke_result_t<const Render&, PassBatch> ForEachBatch(
      std::uint32_t size, BatchLog& log, const Render& render,
      const Idle& idle) {
    using Result = std::invoke_result_t<const Render&, PassBatch>;
    log.Allocate();
    const bool recording = log.IsRecording();
    IdleCall<Result, Idle> waiting(idle);
    for (PassBatch batch = NextTimed(size, waiting, log); !batch.IsEmpty();
         batch = NextTimed(size, waiting, log)) {
      if (!waiting.result().has_value()) {
        return waiting.result();
      }
      const auto start = recording ? std::chrono::steady_clock::now()
                                   : std::chrono::steady_clock::time_point();
      if (auto rendered = render(batch); !rendered.has_value()) {
        return rendered;
      }
      if (recording) {
        log.Record({
            .first = batch.first,
            .passes = batch.size(),
            .time = std::chrono::steady_clock::now() - start,
        });
      }
      log.Count(batch.size());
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

  // Keeps `rest`, and has the devices see it: see ContinueWith.
  void Keep(std::unique_ptr<PassFeed> rest);

  // The next batch of `size` passes, from the feed when there is one,
  // calling `idle` before it waits, else from the counter itself, then
  // from what follows it, if anything.
  [[nodiscard]] PassBatch Next(std::uint32_t size, FeedIdle& idle) {
    if (feed_ != nullptr) {
      return feed_->TakeOrIdle(size, idle);
    }
    const PassBatch batch = Take(size);
    return batch.IsEmpty() ? TakeRest(size) : batch;
  }

  // A batch of `size` passes from what follows the counter, once every pass
  // of it is taken; none when nothing follows it. Out of the hot path: a
  // device calls it for each batch it takes once the counter is exhausted,
  // which on a local render is once, to end the product.
  [[nodiscard]] PassBatch TakeRest(std::uint32_t size);

  // The next `size` passes of a resumed counter with gaps: from the missing
  // range at or after next_, fewer at that range's end, none once no
  // missing pass is left, next_ then set to count_ so that every pass reads
  // as taken.
  [[nodiscard]] PassBatch TakeMissing(std::uint32_t size)
      [[clang::nonblocking]];

  // The next pass to take, on a cache line of its own with rest_: every
  // device's thread writes it, and sharing its line with count_, progress_
  // and feed_, which the devices read with every batch, would make each of
  // those reads miss the cache after every Take (false sharing).
  alignas(std::hardware_destructive_interference_size)
      std::atomic<std::uint64_t> next_{0};
  // What follows the counter, which the devices take from once next_
  // reaches count_; null until ContinueWith, and for good on a local
  // render. Written once, and read only for the batches taken once the
  // counter is exhausted, so it sits on next_'s line, which the devices
  // write anyway. It views kept_rest_.
  std::atomic<PassFeed * UMBRA_NULLABLE> rest_{nullptr};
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
  std::uint64_t held_ = 0;
  // Where ForEachBatch takes its batches from on a worker; null on the
  // coordinator, whose devices take them from next_. Not owned.
  PassFeed* UMBRA_NULLABLE feed_ = nullptr;
  // What rest_ views, kept from ContinueWith until the counter is
  // destroyed; null until then. Written once, before rest_ is.
  std::unique_ptr<PassFeed> kept_rest_;
  // See Stop. Written once, when the run stops, so its line stays in every
  // device's cache until then.
  std::atomic<bool> stopped_{false};
};

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_PASS_COUNTER_H_
