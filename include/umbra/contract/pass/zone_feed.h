// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the image tiles of a render product reach the devices of a render node:
// in blocks. This file owns what a block is.
//
// The problem. The devices of one process take their zones of image tiles from
// a counter in memory, which takes tens of nanoseconds per zone
// (include/umbra/contract/pass/image_tile_counter.h). A render node is a
// process of its own, on the same machine as the coordinator node or on another
// (docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md). To ask
// the coordinator node, a device would send a message and wait for the answer:
// tens of microseconds or more, before every zone.
//
// The solution. The render node asks for much work at once, before its devices
// need it. The coordinator node, the process that directs the render, answers
// with a block: a zone of the image, with every pass left of its image tiles
// (include/umbra/contract/product/image_tiles.h). The devices then take smaller
// zones from the block, which lies in the render node's own memory:
//
//   coordinator node                         render node
//
//   ┌─────────────────┐   a block      ┌──────────────────┐  zones
//   │ ledger          │  image tiles   │ feed             │ ───────▶ cpu0
//   │ next tile: 640  │  64–639        │ left: 320–639    │ ───────▶ cpu1
//   └─────────────────┘ ─────────────▶ └──────────────────┘
//
// The ledger of the product (include/umbra/contract/pass/pass_ledger.h) hands
// each block to one render node, so no two render nodes hold the same image
// tile. The coordinator node renders nothing itself
// (docs/adr/0035-only-the-render-node-renders.md). A pass computes the same
// values on any device, so a block changes where an image tile renders, not
// what it computes.
//
// The size of a block. A block keeps its render node busy for about T, the time
// between two films that the render node sends
// (docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md,
// include/umbra/coordinator/run/film_interval.h). The coordinator node measures
// how fast the render node renders the product, from the films it has sent.
// Near the end of the product, a block holds only a share of what is left.
//
// The requests. The render node asks for the next block while its devices still
// have work (src/network/service/frame_feeds.h). It asks once the image tiles
// that no device has taken yet are fewer than its devices that fit the frame,
// and has one request on its way at a time. So its devices rarely wait. A fast
// render node asks more often than a slow one, and the work balances as it does
// with a counter. The feed itself asks for nothing. It holds the blocks, and
// hands out their image tiles.
//
// A render node that leaves. A render node may leave the run in the middle of a
// product. Its devices give back the image tiles they render at their next
// step, and take no more. The coordinator node knows the passes that the render
// node held and no film of it holds, and hands them out again, before any new
// image tile.
//
// Several products. A frame may have several render products, and each has a
// feed. The coordinator node hands out the image tiles of the first product
// that has some left, in the products' order. So the feed of product 0 may be
// empty while that of product 1 holds work. A device then leaves the empty feed
// and renders product 1, rather than wait. The feeds of a frame share a board
// that says which of them hold work (FeedBoard).
//
// An empty feed is not the end of its product. Another render node may be lost,
// and its image tiles of product 0 may come here. So the feed stays open, and a
// device can come back to it once it holds a block again
// (include/umbra/device/pipeline/frame_render.h). An empty block ends the feed
// for good. The coordinator node sends one once every pass of the product is
// folded into the product film, since no pass can come back after that.

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/zone_size.h"
#include "umbra/contract/product/image_tiles.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// How much work each feed of one frame of a render node holds and still hands
// out, in passes of image tiles, by the feed's product. A device whose feed
// holds nothing asks the board whether another feed has work to render
// instead. A feed takes the board's lock last, after its own. Thread-safe.
class FeedBoard {
 public:
  // The feed of `product` holds `held`.
  void Set(base::quantity::ProductIndex product,
           base::quantity::ImageTilePassTotal held) UMBRA_EXCLUDES(mutex_);

  // Whether a feed other than that of `product` holds work.
  [[nodiscard]] bool HasWorkBesides(base::quantity::ProductIndex product) const
      UMBRA_EXCLUDES(mutex_);

 private:
  mutable std::mutex mutex_;
  // The work each feed holds, by its product's position; 0 for a feed never
  // set.
  std::vector<base::quantity::ImageTilePassTotal> held_
      UMBRA_GUARDED_BY(mutex_);
};

// Is the tag of a feed's changes: a block that arrives, or a change of the
// devices that take.
struct FeedChangeTag {
  using Rep = std::uint64_t;
};

// The blocks that the coordinator node hands a render node for one render
// product. The render node's devices take their zones from them, through a
// ImageTileCounter made over the feed. The render node asks for the blocks, and
// gives the feed each block of its product as it arrives. Thread-safe.
class ZoneFeed final : public PassFeed {
 public:
  // A feed alone, or, with `board`, the feed of `product` in a frame whose
  // feeds share the board. `board` outlives the feed. With a board, a
  // TakeZone that finds the feed empty while another feed of the board holds
  // work gives nothing, rather than wait.
  explicit ZoneFeed(
      FeedBoard* UMBRA_NULLABLE board UMBRA_LIFETIME_CAPTURE_BY_THIS = nullptr,
      base::quantity::ProductIndex product = {});

  // Takes `block`, the next block of the product from the coordinator node. It
  // goes after those the feed holds. An empty block ends the feed once the
  // blocks held are taken.
  void Give(const TakenZone& block) UMBRA_EXCLUDES(mutex_);

  // Ends the feed at once and drops what it holds, as when the coordinator node
  // is gone. Every TakeZone, waiting ones included, gives nothing more.
  void Stop() UMBRA_EXCLUDES(mutex_);

  // Ends the feed for a render node that leaves. Every TakeZone, waiting
  // ones included, gives nothing more. Unlike Stop, Leave keeps the blocks
  // held. A block that arrives later is dropped. The feed sends no pass back.
  // The coordinator node knows the passes that the render node still holds, and
  // hands them out again.
  void Leave() UMBRA_EXCLUDES(mutex_);

  // Wakes a waiting TakeZone to look again, since another feed of the board
  // may now hold work.
  void Nudge() UMBRA_EXCLUDES(mutex_);

  // See PassFeed. The feed is over once an empty block, Stop or
  // Leave ends it, and it holds nothing it hands out.
  [[nodiscard]] bool IsOver() const override UMBRA_EXCLUDES(mutex_);

  // See PassFeed. True once Stop or Leave ends the feed. It takes no lock, so
  // a device may ask after each step.
  [[nodiscard]] bool IsStopping() const override {
    return stopping_.load(std::memory_order_relaxed);
  }

  // See PassFeed. Takes the first image tiles of the first block held, as
  // many as `limit` lets, with its passes. The rest of the block stays at
  // hand. With no block, it gives none while another feed of the board holds
  // work. Otherwise it waits for a block, or for the feed to end, and has
  // `idle` hand the device film over before it waits.
  [[nodiscard]] TakenZone TakeZone(product::Zone image, const ZoneLimit& limit,
                                   FeedIdle& idle) override
      UMBRA_EXCLUDES(mutex_);
  // See PassFeed. The first image tiles of the first block held, as TakeZone
  // takes them, or none.
  [[nodiscard]] TakenZone TryTakeZone(const ZoneLimit& limit) override
      UMBRA_EXCLUDES(mutex_);
  // See PassFeed. The passes of image tiles of the blocks held; none after
  // Stop or Leave.
  [[nodiscard]] base::quantity::ImageTilePassTotal WorkAtHand() const override
      UMBRA_EXCLUDES(mutex_);

  // See PassFeed. Waits until a block arrives, the work at hand runs out, the
  // devices that take change, or the feed ends. The device waits here even when
  // another feed of the board holds work. The work that it left is little, and
  // the faster devices take it soon. Then this feed holds none, and the
  // device's next TakeZone gives nothing, so it goes on to the other feed.
  [[nodiscard]] AfterRefusal AwaitChange(FeedIdle& idle) override
      UMBRA_EXCLUDES(mutex_);

  // See PassFeed. Wakes the devices that wait in AwaitChange.
  void OnTakersChanged() override UMBRA_EXCLUDES(mutex_);

  // The image tiles the devices have taken so far.
  [[nodiscard]] base::quantity::ImageTileCount taken() const
      UMBRA_EXCLUDES(mutex_);

 private:
  // Whether the feed still hands out passes.
  enum class State : std::uint8_t {
    // The feed hands out its blocks, and takes more.
    kOpen,
    // The coordinator node has no pass left for the feed. The feed hands out
    // what it holds, then nothing.
    kLast,
    // The render node leaves. The feed hands out nothing more, and keeps
    // what it holds.
    kLeaving,
    // The feed hands out nothing more.
    kStopped,
  };

  // What TakeZone does once Next has looked at the blocks.
  enum class Then : std::uint8_t {
    // Return the zone.
    kReturn,
    // Wait for a block, or for the feed to end, then look again.
    kWait,
    // Give nothing for now: another feed of the board holds work.
    kMoveOn,
  };

  // What Next decided, under the lock, for TakeZone to carry out.
  struct Step {
    // See Then.
    Then then = Then::kWait;
    // The zone to return under kReturn: empty once the feed has none.
    TakenZone zone{};
  };

  // Looks at the blocks for a zone that `limit` lets. Cuts it from the first
  // block when there is one. Otherwise says whether to wait.
  [[nodiscard]] Step Next(const ZoneLimit& limit) UMBRA_REQUIRES(mutex_);
  // Takes a zone of the first block, which must exist: its first image tiles,
  // as many as `limit` lets, with all the block's passes.
  [[nodiscard]] TakenZone TakeZoneFromFront(const ZoneLimit& limit)
      UMBRA_REQUIRES(mutex_);
  // The work it holds and still hands out.
  [[nodiscard]] base::quantity::ImageTilePassTotal HandedOut() const
      UMBRA_REQUIRES(mutex_);

  // Tells the board, if any, the work the feed now hands out.
  void Post() UMBRA_REQUIRES(mutex_);

  // The board of the frame's feeds, and the feed's product on it. The
  // board is null for a feed alone.
  FeedBoard* UMBRA_NULLABLE board_;
  base::quantity::ProductIndex product_;
  // Guards everything below.
  mutable std::mutex mutex_;
  // Woken when a block arrives or the feed ends.
  std::condition_variable_any arrived_;
  // The blocks it holds, the first one partly taken.
  std::deque<TakenZone> blocks_ UMBRA_GUARDED_BY(mutex_);
  // The passes of image tiles of blocks_.
  base::quantity::ImageTilePassTotal work_ UMBRA_GUARDED_BY(mutex_);
  // See State.
  State state_ UMBRA_GUARDED_BY(mutex_) = State::kOpen;
  // Whether state_ is kLeaving or kStopped, read without the lock.
  std::atomic<bool> stopping_{false};
  // The image tiles handed to the devices.
  base::quantity::ImageTileCount taken_ UMBRA_GUARDED_BY(mutex_);
  // How many times a block arrived or the devices that take changed. A device
  // in AwaitChange waits until the number is another than before. The number
  // wraps around, so a device would miss exactly 2⁶⁴ changes in one wait, which
  // never happen.
  base::quantity::Count<FeedChangeTag> changes_ UMBRA_GUARDED_BY(mutex_);
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
