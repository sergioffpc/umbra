// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The counter from which every device takes its work while a render product
// renders. This file owns what a sample pass is, and how the devices share the
// passes of a product
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).
//
// Sample passes. A render product is one image file. The color of each of its
// pixels is the mean of many samples, and a sample is what one path of light
// brings to the pixel (include/umbra/render/backend/sampler/sampler.h). A
// sample pass is one sample of every pixel of the product's data window, the
// part of the image that is rendered. A product of 16 samples per pixel is thus
// 16 passes, numbered from 0 to 15. Pass s draws sample s of each pixel. The
// random numbers of that sample depend on s, and not on who draws it. So a pass
// computes the same values on any device
// (include/umbra/device/pipeline/device.h).
//
// The problem. Several devices render one product together, and some are much
// faster than others. Say that a product has 16 passes, that gpu0 takes 1 ms
// per pass, and that gpu1 takes 3 ms. With 8 passes each, gpu0 is done after
// 8 ms, and then waits for gpu1 until 24 ms. A fair split would need the speeds
// beforehand, and they change with the scene.
//
// The solution. Nobody splits the passes beforehand. The devices share one
// counter, which holds the number of the next pass to render:
//
// 1. A device takes a batch: a few consecutive passes. It adds the size of the
//    batch to the counter, and gets back the number that the counter held. That
//    is the batch's first pass. The addition is atomic, so two devices that ask
//    at the same moment get different passes.
// 2. The device renders the batch, then comes back for the next one.
// 3. The device stops when the counter has reached the number of passes. The
//    counter cuts the last batch there, so the product gets exactly the samples
//    it asks for.
//
// Here gpu0 takes 3 passes at a time, and gpu1 takes 1. Each box is a batch,
// with the passes it holds:
//
//   ms    0       3       6       9       12
//   gpu1  │ 0     │ 4     │ 8     │ 12    │
//   gpu0  │ 1–3   │ 5–7   │ 9–11  │ 13–15 │
//
// Both are done after 12 ms. The faster device came back with 3 times the
// passes rendered, and no one had to know its speed. With 15 passes, gpu0 would
// ask for 3 at the end, and get 13 and 14.
//
// The size of a batch. Each device sizes its own batches, so that each lasts
// about as long as every other device's. Near the end of the product the
// batches shrink, and a slow device leaves the last passes to the faster ones
// (include/umbra/contract/pass/batch_size.h).
//
// What the devices share. They touch the counter once per batch, never per
// sample. The same goes for all else that they share while a product renders:
// the stop flag, the progress, the request for a copy of the films, and the
// host's copy of each film. Within a batch, a device reads only its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md).
//
// On a render node, the passes come from another process, the coordinator node.
// A feed then stands in for the counter's own number
// (include/umbra/contract/pass/pass_feed.h).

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
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/batch_size.h"
#include "umbra/contract/pass/idle_call.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/takers.h"
#include "umbra/contract/product/image_tiles.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// The passes of one render product, and the counter that the devices take them
// from, as the file description says. The render pass makes one per product as
// it prepares the product, and gives it to every device. The counter takes no
// lock.
//
// In a distributed render, two users each need one half of the class:
// - The coordinator node's ledger takes blocks from the count (Take), and never
//   runs ForEachBatch (include/umbra/contract/pass/pass_ledger.h).
// - A render node's devices run ForEachBatch over a feed, and never touch the
//   count.
//
// The halves are one type for the tests and the benchmarks of the devices.
// Those render a product with no coordinator node. Each device takes its
// batches from the count, through the same ForEachBatch as in a real render.
// With two types, each of them would need a feed in place of the count.
//
// A run that was suspended or that crashed goes on from its checkpoint, a file
// that holds some passes of the product already
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). The counter then hands
// out only the missing passes, in order. They come in one of two shapes:
// - All the passes from some pass on. The counter starts there, and takes
//   batches with one addition, as any counter does.
// - Ranges with gaps between them, such as 4 to 6 and 9 to 15. Passes 7 and 8
//   were in the checkpoint, and the passes before and after them were still at
//   another render node. Take cuts each batch from the first range that is not
//   used up, and never past its end. One addition cannot do that, so Take uses
//   a compare-and-swap.
class PassCounter {
 public:
  // The counter of `samples_per_pixel` passes, at least 1. Its devices count
  // the passes they render into `progress`, if any.
  explicit PassCounter(
      base::quantity::SampleCount samples_per_pixel,
      base::diagnostic::ProgressPhase* UMBRA_NULLABLE progress = nullptr);
  // The counter of a product of `samples_per_pixel` passes, at least 1, of
  // which a checkpoint holds the passes `held`. The counter hands out only the
  // others, and counts `held` into `progress`, if any, at once. It allocates,
  // before any device renders the product.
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
    const std::uint32_t end = first + std::min(batch, count - first);
    return {
        .first = base::quantity::PassIndex(first),
        .end = base::quantity::PassIndex(end),
    };
  }

  // Has the counter count its devices' passes into `progress`, which outlives
  // it. The passes that a checkpoint holds count at once. It serves a counter
  // made before the product's phase: the render pass makes the counter as it
  // prepares the product, and the phase as the first device starts it. Called
  // once, before any device takes a pass. The call happens before every
  // device's first Take, as std::call_once ensures.
  void SetProgress(base::diagnostic::ProgressPhase& progress
                       UMBRA_LIFETIME_CAPTURE_BY_THIS) {
    progress_ = &progress;
    progress.Add(held_.Value());
  }

  // Says that `devices` devices take the product's passes (Takers::Expect).
  // Called once, before any device takes a pass.
  void ExpectDevices(base::quantity::DeviceCount devices) {
    takers_.Expect(devices);
  }

  // Stops handing out passes, as a run that suspends or is cancelled asks
  // (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). Every device
  // finishes the batch it renders, and takes no other. The feed, if any,
  // is told, so a device that waits there stops waiting. Callable from any
  // thread, once or more.
  void Stop();

  // Whether ForEachBatch, once it returns, is done with the product for good.
  // Always true for a counter with no feed. With one, the feed says
  // (PassFeed::IsOver).
  [[nodiscard]] bool IsOver() const {
    return feed_ == nullptr || feed_->IsOver();
  }

  // Whether the feed holds passes that ForEachBatch would take at once. Never
  // true without a feed: the devices then take passes until none is left.
  [[nodiscard]] bool HasAtHand() const {
    return feed_ != nullptr && feed_->HasAtHand();
  }

  // Whether the passes that a device loses go back, to be handed out again.
  // That takes a feed that accepts them (PassFeed::CanTakeBack). A counter with
  // no feed hands out no pass twice.
  [[nodiscard]] bool CanTakeBack() const {
    return feed_ != nullptr && feed_->CanTakeBack();
  }

  // Says that a device failed, and lost `lost`'s passes: it took them, and
  // no film of them reaches the host (film::FilmHandOff::Lost). The feed,
  // if any, is told (PassFeed::Lost). Called from the device's thread, as
  // its render fails.
  void Lose(const film::LostPasses& lost) {
    if (feed_ != nullptr && !lost.ranges.IsEmpty()) {
      feed_->Lost(lost);
    }
  }

  // Sets `image`, the zone of the product's whole image, of which each batch
  // of ForEachBatch is. Called once, before any device takes a pass.
  void SetImage(product::Zone image) { image_ = image; }

  // The next block of `image`, the product's whole image, for a CPU device or
  // a GPU. With a feed, the feed's next block (PassFeed::TakeBlock), which
  // calls `idle` before it waits. Without one, its next zone of `size` image
  // tiles (product::ZonesOf), with every pass the counter hands out. A resumed
  // counter with gaps gives each zone once per missing range. An empty block
  // once none is left, or once the counter is stopped.
  [[nodiscard]] Block TakeBlock(product::Zone image,
                                base::quantity::ImageTileCount size,
                                FeedIdle& idle);
  // The next block, as TakeBlock gives it, when one is at hand. Never waits.
  [[nodiscard]] Block TryTakeBlock(product::Zone image,
                                   base::quantity::ImageTileCount size);

  // Says that a device rendered the passes of `step`, some passes of some
  // image tiles of a block, of an image of `image_tiles`. Counts them into
  // the progress, as passes of the whole image, and tells the feed, if any
  // (PassFeed::Rendered). Callable from any thread. It takes no lock.
  void Rendered(const Block& step, base::quantity::ImageTileCount image_tiles);

  // Whether Stop was called.
  [[nodiscard]] bool IsStopped() const [[clang::nonblocking]] {
    return stopped_.load(std::memory_order_relaxed);
  }

  // Whether the counter or its feed stopped (PassFeed::IsStopping): a device
  // then gives each image tile back at its next step.
  [[nodiscard]] bool IsStopping() const {
    return IsStopped() || (feed_ != nullptr && feed_->IsStopping());
  }

  // The loop of a device that takes batches. It runs on the thread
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
  // When `size` gives no pass, the device steps aside: it leaves the last
  // passes to faster devices (include/umbra/contract/pass/takers.h). With no
  // feed, it leaves the product. With one, it waits in PassFeed::AwaitChange,
  // then sizes its batch again.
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
    size.Begin();
    Taker taking(takers_, size.PassTime(), feed_);
    IdleCall<Result, Idle> waiting(idle, log);
    for (film::PassBatch batch = NextTimed(size, taking, waiting, log);
         !batch.IsEmpty(); batch = NextTimed(size, taking, waiting, log)) {
      if (!waiting.result().has_value()) {
        // The device failed to hand its film over, and renders no batch
        // since. So the batch taken after goes back, none of it finished.
        Lose({
            .ranges = film::ZonePasses(image_, film::PassRanges{batch}),
            .finished = {},
        });
        return waiting.result();
      }
      const auto start = std::chrono::steady_clock::now();
      taking.Renders(start, batch.size(), size.PassTime());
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
        feed_->Rendered({.zone = image_, .passes = batch});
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
  // The batch of no pass that a counter gives once none is left. It lies
  // past the product's last pass.
  [[nodiscard]] film::PassBatch None() const [[clang::nonblocking]] {
    const base::quantity::PassIndex past = base::quantity::PassIndex() + count_;
    return {.first = past, .end = past};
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
            .others = OtherDevices(),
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

  // The next pass to take, as its raw number. A core reads and writes memory in
  // cache lines, small pieces of fixed size. Every device's thread writes
  // next_, and a write takes the line away from every other core's cache. The
  // devices read count_, progress_ and feed_ with every batch. On the line of
  // next_, those fields would have to be fetched again after every Take (false
  // sharing). So next_ has a line of its own.
  alignas(std::hardware_destructive_interference_size)
      std::atomic<std::uint32_t> next_{0};
  // The next block TakeBlock hands out without a feed, as its raw number:
  // the zone's index times the missing ranges, plus the range's. The devices
  // write it as they write next_, so it shares next_'s line.
  std::atomic<std::uint32_t> next_block_{0};
  // The passes of image tiles that Rendered counted, written after each step
  // of an image tile, on next_'s line too.
  std::atomic<std::uint64_t> rendered_{0};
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
  // The first pass the counter hands out. Read-only once the counter is made.
  base::quantity::PassIndex first_;
  // The zone of the product's whole image (SetImage), for ForEachBatch.
  product::Zone image_;
  // See Stop. Written once, when the run stops. So its line stays in every
  // device's cache until then.
  std::atomic<bool> stopped_{false};
  // The devices in ForEachBatch, and their times per pass. Each device
  // writes its seat once per batch, and reads the others' once per batch. So
  // the seats that share a line with the fields above cost a miss per batch
  // at most.
  Takers takers_;
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
