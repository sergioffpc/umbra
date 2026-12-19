// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Blocks of passes carry the sample passes of a render product to the
// devices of a render node. The render node is another process than the
// counter, on the same machine or another
// (docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md). This
// file owns the theory of blocks. The counter and its batches are in
// include/umbra/device/pass_counter.h.
//
// Why blocks. On one machine, every device takes batches of passes from one
// atomic counter. A fetch_add costs tens of nanoseconds per batch. Across a
// network, that fetch_add becomes a round trip of tens of microseconds or
// more. A device would wait for it before each batch.
//
// So the counter stays on the coordinator node, in the product frame's ledger
// (include/umbra/coordinator/pass_ledger.h). A render node takes a block of
// passes from it at once, over its connection. A block is a range of
// consecutive passes [first, end). The same PassCounter::Take that cuts a
// device's batches cuts the block: at least one pass, fewer at the end. The
// coordinator node has no devices
// (docs/adr/0035-only-the-render-node-renders.md). So each pass goes to the
// block of one render node.
//
// The render node's devices then take their batches from the render node's
// blocks, as they would from the counter. Pass s is the same computation on
// any device
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). So a
// block changes where a pass renders, not what it computes.
//
// The size of a block. The coordinator node sizes each render node's blocks. It
// measures the render node's rate on the product from the render node's
// folded films. A block then keeps the render node busy for about its film
// interval T (docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md,
// include/umbra/coordinator/film_interval.h).
//
// The requests. The render node asks for the next block while its devices
// still hold passes (src/remote/frame_feeds.h):
//
// - it asks once the passes at hand are fewer than its devices that fit the
//   frame;
// - it keeps one request at a time.
//
// So its devices rarely wait for the round trip. A render node that renders
// faster asks more often. The load balances itself, as with the counter. The
// feed only holds the blocks and hands out their passes. The feed sizes
// nothing and asks for nothing.
//
// A render node that leaves. A render node may leave in the middle of a
// product. Its devices take no more batches and finish those they hold. So
// the passes it rendered are the first passes of its blocks, in the order
// the blocks arrived. The rest of its blocks go back to the coordinator node as
// returned ranges (include/umbra/coordinator/pass_ledger.h). The next block
// takes the returned ranges before new passes.
//
// Several products. A frame has several products, and each has its own
// feed. The coordinator node hands out the passes of the oldest product that
// has passes to hand out. Once a product's passes are all handed out, the next
// request takes the next product's passes. The first product's last films are
// still on their way meanwhile.
//
// A device whose feed holds nothing does not wait there while another feed
// of the frame holds passes. The device leaves for that other feed
// (FeedBoard). Passes of a product may still come back, from a render node
// lost or leaving, until the coordinator node folds the whole product. So the
// feed the device left stays open. A block of that product reopens the
// feed, and the device goes back to it. Only the coordinator node's empty block
// ends a feed for good (IsOver). The coordinator node sends the empty block
// once every pass of the product is folded.

#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/pass_counter.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

// The passes that each feed of one frame of a render node holds and still
// hands out, by the index of its product. The board tells a device whose
// feed holds nothing whether another feed holds passes to render instead.
// A feed takes the board's lock last, after its own. Thread-safe.
class FeedBoard {
 public:
  // The feed of the `index`th product holds `held` passes.
  void Set(std::size_t index, std::uint32_t held) UMBRA_EXCLUDES(mutex_);

  // Whether a feed other than the `index`th's holds passes.
  [[nodiscard]] bool HasPassesBesides(std::size_t index) const
      UMBRA_EXCLUDES(mutex_);

 private:
  mutable std::mutex mutex_;
  // The passes each feed holds, by index; 0 for a feed never set.
  std::vector<std::uint32_t> held_ UMBRA_GUARDED_BY(mutex_);
};

// The blocks that the coordinator node hands a render node for one render
// product. The render node's devices take their batches from them (see
// device::PassCounter's constructor from a feed). The feed asks for nothing.
// The render node asks for the blocks, and gives the feed each block of its
// product as it arrives (see the file description). Thread-safe.
class BlockFeed final : public device::PassFeed {
 public:
  // A feed alone, or, with `board`, the feed of the `index`th product of a
  // frame whose feeds share the board. `board` outlives the feed. With a
  // board, a Take that finds the feed empty gives nothing, rather than
  // wait, while another feed of the board holds passes.
  explicit BlockFeed(
      FeedBoard* UMBRA_NULLABLE board UMBRA_LIFETIME_CAPTURE_BY_THIS = nullptr,
      std::size_t index = 0);

  // Takes `block`, the next block of the product from the coordinator node. Its
  // passes go after those the feed holds. An empty block ends the feed once
  // the passes held are taken.
  void Give(device::PassBatch block) UMBRA_EXCLUDES(mutex_);

  // Ends the feed at once and drops what it holds, as when the coordinator node
  // is gone. Every Take, waiting ones included, gives nothing more.
  void Stop() UMBRA_EXCLUDES(mutex_);

  // Ends the feed for a render node that leaves. Every Take, waiting ones
  // included, gives nothing more. Unlike Stop, Leave keeps the blocks held.
  // A block that arrives later is dropped. The coordinator node returns its
  // passes itself, as it does those of the blocks held.
  void Leave() UMBRA_EXCLUDES(mutex_);

  // Wakes a waiting Take to look again, since another feed of the board
  // may now hold passes.
  void Nudge() UMBRA_EXCLUDES(mutex_);

  // See device::PassFeed. The feed is over once an empty block, Stop or
  // Leave ends it, and it holds nothing it hands out.
  [[nodiscard]] bool IsOver() const override UMBRA_EXCLUDES(mutex_);

  // See device::PassFeed. The passes the feed holds and hands out; none
  // after Stop or Leave.
  [[nodiscard]] std::uint32_t AtHand() const override UMBRA_EXCLUDES(mutex_);

  // See device::PassFeed. Cuts the batch from the first block held. With
  // no block, Take gives none while another feed of the board holds passes.
  // Otherwise Take waits for a block, or for the feed to end.
  [[nodiscard]] device::PassBatch Take(std::uint32_t size) override
      UMBRA_EXCLUDES(mutex_);
  // Take, which has `idle` hand the device film over before Take waits.
  [[nodiscard]] device::PassBatch TakeOrIdle(std::uint32_t size,
                                             device::FeedIdle& idle) override
      UMBRA_EXCLUDES(mutex_);

  // The passes the devices have taken so far.
  [[nodiscard]] std::uint32_t taken() const UMBRA_EXCLUDES(mutex_);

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
    // The batch to return under kReturn: empty once the feed has none.
    device::PassBatch batch{.first = 0, .end = 0};
  };

  // Take, which calls `idle`, if any, before its first wait.
  [[nodiscard]] device::PassBatch Taken(std::uint32_t size,
                                        device::FeedIdle* UMBRA_NULLABLE idle)
      UMBRA_EXCLUDES(mutex_);
  // Looks at the blocks for a batch of `size` passes. Cuts the batch from
  // the first block when there is one. Otherwise says whether to wait.
  [[nodiscard]] Step Next(std::uint32_t size) UMBRA_REQUIRES(mutex_);
  // Takes a batch of `size` passes from the first block, which must exist.
  // The batch holds at least one pass, and no more than the block holds.
  [[nodiscard]] device::PassBatch TakeFromFront(std::uint32_t size)
      UMBRA_REQUIRES(mutex_);

  // The passes it holds and still hands out.
  [[nodiscard]] std::uint32_t HandedOut() const UMBRA_REQUIRES(mutex_);

  // Tells the board, if any, the passes the feed now hands out.
  void Post() UMBRA_REQUIRES(mutex_);

  // The board of the frame's feeds, and the product's index on it. The
  // board is null for a feed alone.
  FeedBoard* UMBRA_NULLABLE board_;
  std::size_t index_;
  // Guards everything below.
  mutable std::mutex mutex_;
  // Woken when a block arrives or the feed ends.
  std::condition_variable_any arrived_;
  // The blocks it holds, the first one partly taken.
  std::deque<device::PassBatch> blocks_ UMBRA_GUARDED_BY(mutex_);
  // The passes of blocks_.
  std::uint32_t held_ UMBRA_GUARDED_BY(mutex_) = 0;
  // See State.
  State state_ UMBRA_GUARDED_BY(mutex_) = State::kOpen;
  // The passes handed to the devices.
  std::uint32_t taken_ UMBRA_GUARDED_BY(mutex_) = 0;
};

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END
