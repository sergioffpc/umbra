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
// faster than others. A fair split of the image beforehand would need the
// speeds, and they change with the scene and across the image.
//
// The solution. Nobody splits the image beforehand. The image tiles of a
// product are numbered along a path through the image
// (include/umbra/contract/product/image_tiles.h), and the devices share one
// counter, which holds the number of the next image tile that no device has
// taken. A device takes a zone, a run of the next image tiles, with every pass
// of each (docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md),
// renders it, and comes back for the next one. A faster device comes back
// sooner, and takes more image tiles, and no one had to know its speed. Each
// device sizes its own zones, so that a slow device leaves the last image
// tiles to the faster ones (include/umbra/contract/pass/zone_size.h).
//
// What the devices share. They touch the counter once per zone, never per
// sample. The same goes for all else that they share while a product renders:
// the stop flag, the progress, the request for a copy of the films, and the
// host's copy of each film. Within a zone, a device reads only its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md).
//
// On a render node, the zones come from another process, the coordinator node.
// A feed then stands in for the counter's own number
// (include/umbra/contract/pass/pass_feed.h).

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <new>
#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/takers.h"
#include "umbra/contract/pass/zone_size.h"
#include "umbra/contract/product/image_tiles.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// The image tiles of one render product, and the counter that the devices take
// them from, as the file description says. The render pass makes one per
// product as it prepares the product, and gives it to every device. The counter
// takes no lock.
class ImageTileCounter {
 public:
  // The counter of `samples_per_pixel` passes, at least 1. Its devices count
  // the passes they render into `progress`, if any.
  explicit ImageTileCounter(
      base::quantity::SampleCount samples_per_pixel,
      base::diagnostic::ProgressPhase* UMBRA_NULLABLE progress = nullptr);
  // The counter of a render node's devices. TakeZone takes its zones from
  // `feed`, which outlives the counter.
  ImageTileCounter(base::quantity::SampleCount samples_per_pixel,
                   PassFeed& feed UMBRA_LIFETIME_CAPTURE_BY_THIS);

  // The number of passes: one per sample of the product's samples per
  // pixel.
  [[nodiscard]] base::quantity::PassCount count() const { return count_; }

  // Whether the counter has handed out every image tile of the product. Never
  // true for a counter with a feed, which counts nothing as taken.
  [[nodiscard]] bool HasHandedOutEveryImageTile() const {
    return handed_out_.load(std::memory_order_relaxed);
  }

  // Has the counter count its devices' passes into `progress`, which outlives
  // it. It serves a counter made before the product's phase: the render pass
  // makes the counter as it prepares the product, and the phase as the first
  // device starts it. Called once, before any device takes a zone. The call
  // happens before every device's first TakeZone, as std::call_once ensures.
  void SetProgress(base::diagnostic::ProgressPhase& progress
                       UMBRA_LIFETIME_CAPTURE_BY_THIS) {
    progress_ = &progress;
  }

  // Says that `devices` devices take the product's passes (Takers::Expect).
  // Called once, before any device takes a pass.
  void ExpectDevices(base::quantity::DeviceCount devices) {
    takers_.Expect(devices);
  }

  // Stops handing out passes, as a run that suspends or is cancelled asks
  // (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). Every device
  // gives back the image tiles it renders at its next step, and takes no
  // other zone. The feed, if any,
  // is told, so a device that waits there stops waiting. Callable from any
  // thread, once or more.
  void Stop();

  // Whether a device that TakeZone gave no zone is done with the product for
  // good.
  // Always true for a counter with no feed. With one, the feed says
  // (PassFeed::IsOver).
  [[nodiscard]] bool IsOver() const {
    return feed_ == nullptr || feed_->IsOver();
  }

  // Whether the feed holds work that TakeZone would take at once. Never true
  // without a feed: the devices then take zones until none is left.
  [[nodiscard]] bool HasAtHand() const {
    return feed_ != nullptr &&
           feed_->WorkAtHand() > base::quantity::ImageTilePassTotal();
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
    if (feed_ != nullptr && !lost.passes.IsEmpty()) {
      feed_->Lost(lost);
    }
  }

  // The next zone for a device that renders each image tile through all its
  // passes, as a CPU device does
  // (docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md), as
  // large as `limit` lets. `image` is the zone of the product's whole image.
  // - With a feed, a zone of the feed's next block (PassFeed::TakeZone). It
  //   calls `idle` before it waits.
  // - Without one, the next image tiles of `image` with every pass.
  // An empty block once none is left, or once the counter is stopped.
  [[nodiscard]] TakenZone TakeZone(product::Zone image, const ZoneLimit& limit,
                                   FeedIdle& idle);
  // The next zone, as TakeZone gives it, when one is at hand. Never waits.
  [[nodiscard]] TakenZone TryTakeZone(product::Zone image,
                                      const ZoneLimit& limit);
  // The work at hand for TakeZone, in passes of image tiles: the feed's, or
  // what is left of `image` without one.
  [[nodiscard]] base::quantity::ImageTilePassTotal WorkAtHand(
      product::Zone image) const;
  // Waits as PassFeed::AwaitChange does, for a device that stepped aside
  // from the zones at hand. Without a feed, gives kLeave at once.
  [[nodiscard]] AfterRefusal AwaitChange(FeedIdle& idle);
  // Has a device that renders zones join the devices that take from the
  // counter, as `taker`, with `time`, its time per pass of an image tile, if
  // it has one. It wakes the devices that wait on the feed, if any, as it
  // leaves.
  void Join(std::optional<Taker>& taker,
            std::optional<std::chrono::duration<double>> time) {
    taker.emplace(takers_, time, feed_);
  }
  // The devices that take now (Takers::count).
  [[nodiscard]] base::quantity::DeviceCount takers() const {
    return takers_.count();
  }

  // Says that a device rendered the passes of `step`, some passes of some
  // image tiles of a block, of an image of `image_tiles`. Counts them into
  // the progress, as passes of the whole image, and tells the feed, if any
  // (PassFeed::Rendered). Callable from any thread. It takes no lock.
  void Rendered(const TakenZone& step,
                base::quantity::ImageTileCount image_tiles);

  // Whether Stop was called.
  [[nodiscard]] bool IsStopped() const [[clang::nonblocking]] {
    return stopped_.load(std::memory_order_relaxed);
  }

  // Whether the counter or its feed stopped (PassFeed::IsStopping): a device
  // then gives each image tile back at its next step.
  [[nodiscard]] bool IsStopping() const {
    return IsStopped() || (feed_ != nullptr && feed_->IsStopping());
  }

 private:
  // The next image tile TakeZone hands out without a feed, as its raw
  // number. A core reads and writes memory in cache lines, small pieces of
  // fixed size. Every device's thread writes next_block_, and a write takes
  // the line away from every other core's cache. The devices read count_,
  // progress_ and feed_ with every zone. On the line of next_block_, those
  // fields would have to be fetched again after every zone (false sharing).
  // So next_block_ has a line of its own.
  alignas(std::hardware_destructive_interference_size)
      std::atomic<std::uint64_t> next_block_{0};
  // The passes of image tiles that Rendered counted, written after each step
  // of an image tile, on next_block_'s line too.
  std::atomic<std::uint64_t> rendered_{0};
  // See HasHandedOutEveryImageTile, on next_block_'s line too.
  std::atomic<bool> handed_out_{false};
  // The passes of the product. This field, progress_ and feed_ are only
  // read once the counter is made. So their cache line stays in every
  // device's cache.
  alignas(std::hardware_destructive_interference_size)
      base::quantity::PassCount count_;
  // What Rendered counts each step into. Null when nothing shows progress.
  // Not owned: it outlives the counter.
  base::diagnostic::ProgressPhase* UMBRA_NULLABLE progress_ = nullptr;
  // Where TakeZone takes its zones from on a render node. Null for a
  // counter whose devices take them from next_block_. Not owned.
  PassFeed* UMBRA_NULLABLE feed_ = nullptr;
  // See Stop. Written once, when the run stops. So its line stays in every
  // device's cache until then.
  std::atomic<bool> stopped_{false};
  // The devices that take zones, and their times per pass of an image tile.
  // Each device writes its seat once per zone, and reads the others' once
  // per zone. So the seats that share a line with the fields above cost a
  // miss per zone at most.
  Takers takers_;
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
