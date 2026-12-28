// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the sample passes of a render product reach the devices of a render node:
// in blocks. A pass is one sample of every pixel
// (include/umbra/contract/pass/pass_counter.h). This file owns what a block of
// passes is.
//
// The problem. The devices of one process take their passes from a counter in
// memory, which takes tens of nanoseconds per batch. A render node is a process
// of its own, on the same machine as the counter or on another
// (docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md). To ask
// that counter, a device would send a message and wait for the answer: tens of
// microseconds or more, before every batch.
//
// The solution. The render node asks for many passes at once, before its
// devices need them. The coordinator node, the process that directs the render,
// answers with a block: a zone of the image and a range of consecutive passes
// (include/umbra/contract/product/image_tiles.h). Every zone of a run is the
// whole image. The devices then take their batches from the block, which lies
// in the render node's own memory:
//
//   coordinator node                      render node
//
//   ┌───────────────┐    a block     ┌────────────────┐  batches
//   │ ledger        │  passes 8–47   │ feed           │ ─────────▶ cpu0
//   │ next pass: 48 │ ─────────────▶ │ left: 20–47    │ ─────────▶ cpu1
//   └───────────────┘                └────────────────┘
//
// The ledger holds the counter of the product
// (include/umbra/contract/pass/pass_ledger.h). It hands each block to one
// render node, so no two render nodes hold the same pass. The coordinator node
// renders nothing itself (docs/adr/0035-only-the-render-node-renders.md). A
// pass computes the same values on any device, so a block changes where a pass
// renders, not what it computes.
//
// The size of a block. A block keeps its render node busy for about T, the time
// between two films that the render node sends
// (docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md,
// include/umbra/coordinator/run/film_interval.h). The coordinator node measures
// how fast the render node renders the product, from the films it has sent. At
// 4 passes per second and a T of 5 s, a block holds 20 passes. Near the end of
// the product, a block holds only what is left.
//
// The requests. The render node asks for the next block while its devices still
// have passes (src/network/service/frame_feeds.h). It asks once the passes that
// no device has taken yet are fewer than its devices that fit the frame, and
// has one request on its way at a time. So its devices rarely wait. A fast
// render node asks more often than a slow one, and the work balances as it does
// with a counter. The feed itself asks for nothing. It holds the blocks, and
// hands out their passes.
//
// A render node that leaves. A render node may leave the run in the middle of a
// product. Its devices finish the batches they hold, and take no more. The feed
// handed out its blocks from front to back, in the order they came. So the
// passes rendered are the first ones of those blocks. The others go back: the
// coordinator node knows that the render node held them, and hands them out
// again, before any new pass.
//
// Several products. A frame may have several render products, and each has a
// feed. The coordinator node hands out the passes of the first product that has
// some left, in the products' order. So the feed of product 0 may be empty
// while that of product 1 holds passes. A device then leaves the empty feed and
// renders product 1, rather than wait. The feeds of a frame share a board that
// says which of them hold passes (FeedBoard).
//
// An empty feed is not the end of its product. Another render node may be lost,
// and its passes of product 0 may come here. So the feed stays open, and a
// device can come back to it once it holds a block again
// (include/umbra/device/pipeline/frame_render.h). A block with no pass in it
// ends the feed for good. The coordinator node sends one once every pass of the
// product is folded into the product film, since no pass can come back after
// that.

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
#include "umbra/contract/pass/pass_counter.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/zone_size.h"
#include "umbra/contract/product/image_tiles.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// How many passes each feed of one frame of a render node holds and still hands
// out, by the feed's product. A device whose feed holds nothing asks the board
// whether another feed has passes to render instead. A feed takes the board's
// lock last, after its own. Thread-safe.
class FeedBoard {
 public:
  // The feed of `product` holds `held` passes.
  void Set(base::quantity::ProductIndex product, base::quantity::PassTotal held)
      UMBRA_EXCLUDES(mutex_);

  // Whether a feed other than that of `product` holds passes.
  [[nodiscard]] bool HasPassesBesides(
      base::quantity::ProductIndex product) const UMBRA_EXCLUDES(mutex_);

 private:
  mutable std::mutex mutex_;
  // The passes each feed holds, by its product's position; 0 for a feed
  // never set.
  std::vector<base::quantity::PassTotal> held_ UMBRA_GUARDED_BY(mutex_);
};

// Is the tag of a feed's changes: a block that arrives, or a change of the
// devices that take.
struct FeedChangeTag {
  using Rep = std::uint64_t;
};

// The blocks that the coordinator node hands a render node for one render
// product. The render node's devices take their batches from them, through a
// PassCounter made over the feed. The render node asks for the blocks, and
// gives the feed each block of its product as it arrives. Thread-safe.
class BlockFeed final : public PassFeed {
 public:
  // A feed alone, or, with `board`, the feed of `product` in a frame whose
  // feeds share the board. `board` outlives the feed. With a board, a Take that
  // finds the feed empty while another feed of the board holds passes gives
  // nothing, rather than wait.
  explicit BlockFeed(
      FeedBoard* UMBRA_NULLABLE board UMBRA_LIFETIME_CAPTURE_BY_THIS = nullptr,
      base::quantity::ProductIndex product = {});

  // Takes `block`, the next block of the product from the coordinator node. Its
  // passes go after those the feed holds. An empty block ends the feed once
  // the passes held are taken.
  void Give(const Block& block) UMBRA_EXCLUDES(mutex_);

  // Ends the feed at once and drops what it holds, as when the coordinator node
  // is gone. Every Take, waiting ones included, gives nothing more.
  void Stop() UMBRA_EXCLUDES(mutex_);

  // Ends the feed for a render node that leaves. Every Take, waiting ones
  // included, gives nothing more. Unlike Stop, Leave keeps the blocks held. A
  // block that arrives later is dropped. The feed sends no pass back. The
  // coordinator node knows the passes that the render node still holds, and
  // hands them out again.
  void Leave() UMBRA_EXCLUDES(mutex_);

  // Wakes a waiting Take to look again, since another feed of the board
  // may now hold passes.
  void Nudge() UMBRA_EXCLUDES(mutex_);

  // See PassFeed. The feed is over once an empty block, Stop or
  // Leave ends it, and it holds nothing it hands out.
  [[nodiscard]] bool IsOver() const override UMBRA_EXCLUDES(mutex_);

  // See PassFeed. True once Stop or Leave ends the feed. It takes no lock, so
  // a device may ask after each step.
  [[nodiscard]] bool IsStopping() const override {
    return stopping_.load(std::memory_order_relaxed);
  }

  // See PassFeed. The passes the feed holds and hands out, the passes of
  // each block added up; none after Stop or Leave. A count past 32 bits
  // reads as the largest.
  [[nodiscard]] base::quantity::PassCount AtHand() const override
      UMBRA_EXCLUDES(mutex_);

  // See PassFeed. Cuts the batch from the first block held. With no block, Take
  // gives none while another feed of the board holds passes. Otherwise it waits
  // for a block, or for the feed to end.
  [[nodiscard]] film::PassBatch Take(base::quantity::PassCount size) override
      UMBRA_EXCLUDES(mutex_);
  // Take, which has `idle` hand the device film over before Take waits.
  [[nodiscard]] film::PassBatch TakeOrIdle(base::quantity::PassCount size,
                                           FeedIdle& idle) override
      UMBRA_EXCLUDES(mutex_);

  // See PassFeed. Takes the first image tiles of the first block held, as
  // many as `limit` lets, with its passes, and gives, waits or moves on as
  // TakeOrIdle does. The rest of the block stays at hand.
  [[nodiscard]] Block TakeBlock(product::Zone image, const ZoneLimit& limit,
                                FeedIdle& idle) override UMBRA_EXCLUDES(mutex_);
  // See PassFeed. The first image tiles of the first block held, as TakeBlock
  // takes them, or none.
  [[nodiscard]] Block TryTakeBlock(const ZoneLimit& limit) override
      UMBRA_EXCLUDES(mutex_);
  // See PassFeed. The passes of image tiles of the blocks held; none after
  // Stop or Leave.
  [[nodiscard]] base::quantity::ImageTilePassTotal WorkAtHand() const override
      UMBRA_EXCLUDES(mutex_);

  // See PassFeed. Waits until a block arrives, the passes at hand run out, the
  // devices that take change, or the feed ends. The device waits here even when
  // another feed of the board holds passes. The passes that it left are few,
  // and the faster devices take them soon. Then this feed holds none, and the
  // device's next Take gives nothing, so it goes on to the other feed.
  [[nodiscard]] AfterRefusal AwaitChange(FeedIdle& idle) override
      UMBRA_EXCLUDES(mutex_);

  // See PassFeed. Wakes the devices that wait in AwaitChange.
  void OnTakersChanged() override UMBRA_EXCLUDES(mutex_);

  // The passes the devices have taken so far, the passes of each block
  // added up.
  [[nodiscard]] base::quantity::PassTotal taken() const UMBRA_EXCLUDES(mutex_);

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

  // What Take does once Next has looked at the blocks.
  enum class Then : std::uint8_t {
    // Return the batch.
    kReturn,
    // Wait for a block, or for the feed to end, then look again.
    kWait,
    // Give nothing for now: another feed of the board holds passes.
    kMoveOn,
  };

  // What Next decided, under the lock, for Take to carry out.
  struct Step {
    // See Then.
    Then then = Then::kWait;
    // The passes to return under kReturn, with their zone: empty once the
    // feed has none.
    Block batch{};
  };

  // What Taken cuts from the first block: a batch of `passes` passes of its
  // whole zone, or, with `zone`, a zone of its first image tiles with all its
  // passes.
  struct Cut {
    base::quantity::PassCount passes;
    const ZoneLimit* UMBRA_NULLABLE zone = nullptr;
  };
  // Take, which calls `idle`, if any, before its first wait, and cuts as `cut`
  // says.
  [[nodiscard]] Block Taken(Cut cut, FeedIdle* UMBRA_NULLABLE idle)
      UMBRA_EXCLUDES(mutex_);
  // Looks at the blocks for what `cut` asks. Cuts it from the first block when
  // there is one. Otherwise says whether to wait.
  [[nodiscard]] Step Next(Cut cut) UMBRA_REQUIRES(mutex_);
  // Takes a zone of the first block, which must exist: its first image tiles,
  // as many as `limit` lets, with all the block's passes.
  [[nodiscard]] Block TakeZoneFromFront(const ZoneLimit& limit)
      UMBRA_REQUIRES(mutex_);
  // Takes the passes that the first block holds from the counts of what the
  // feed holds, once its last image tile is taken.
  void UsedUp() UMBRA_REQUIRES(mutex_);
  // Takes a batch of `size` passes from the first block, which must exist,
  // with the block's zone. The batch holds at least one pass, and no more
  // than the block holds.
  [[nodiscard]] Block TakeFromFront(base::quantity::PassCount size)
      UMBRA_REQUIRES(mutex_);

  // The passes it holds and still hands out.
  [[nodiscard]] base::quantity::PassTotal HandedOut() const
      UMBRA_REQUIRES(mutex_);

  // Tells the board, if any, the passes the feed now hands out.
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
  std::deque<Block> blocks_ UMBRA_GUARDED_BY(mutex_);
  // The passes of blocks_.
  base::quantity::PassTotal held_ UMBRA_GUARDED_BY(mutex_);
  // The passes of image tiles of blocks_.
  base::quantity::ImageTilePassTotal work_ UMBRA_GUARDED_BY(mutex_);
  // See State.
  State state_ UMBRA_GUARDED_BY(mutex_) = State::kOpen;
  // Whether state_ is kLeaving or kStopped, read without the lock.
  std::atomic<bool> stopping_{false};
  // The passes handed to the devices.
  base::quantity::PassTotal taken_ UMBRA_GUARDED_BY(mutex_);
  // How many times a block arrived or the devices that take changed. A device
  // in AwaitChange waits until the number is another than before. The number
  // wraps around, so a device would miss exactly 2⁶⁴ changes in one wait, which
  // never happen.
  base::quantity::Count<FeedChangeTag> changes_ UMBRA_GUARDED_BY(mutex_);
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
