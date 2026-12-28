// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Where the devices of a render node get their sample passes. A pass is one
// sample of every pixel (include/umbra/contract/pass/pass_counter.h). This file
// owns what a pass feed is.
//
// The problem. Devices of one process share a counter in memory, and take their
// batches of passes from it. A render node is a process of its own, and often
// on a machine of its own. The passes of its products are counted elsewhere, by
// the coordinator node, the process that directs the render
// (docs/adr/0035-only-the-render-node-renders.md). The devices cannot reach
// that counter.
//
// The solution. The coordinator node sends the render node passes over the
// network, many at a time, as a block (include/umbra/contract/pass/blocks.h). A
// feed holds what has come, and stands in for the counter:
//
//   one process:    PassCounter ──────────────────────── batches ──▶ device
//   a render node:  coordinator node ─ blocks ─▶ feed ── batches ──▶ device
//
// The devices run the same loop in both cases (PassCounter::ForEachBatch).
//
// What a feed adds. A counter always has an answer: the next passes, or none,
// for good. A feed may also have none now and more later. So the device may
// have to wait, and two things follow:
//
// - Before a device waits, it hands over its film, which holds what it has
//   rendered. On a render node, a film leaves for the coordinator node only
//   after a batch. A device that waits renders no batch, so the passes it has
//   rendered would wait with it. The device hands the film over on its own
//   thread, the only one that may read the device film
//   (include/umbra/contract/film/host_film.h).
// - A device that finds no pass is not always done with the product (IsOver).
//
// BlockFeed is the feed that holds the blocks
// (include/umbra/contract/pass/blocks.h).

#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/pass/zone_size.h"
#include "umbra/contract/product/image_tiles.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// A block: the passes of a zone that the coordinator node hands one render
// node (include/umbra/contract/pass/blocks.h owns it).
struct Block {
  // The image tiles of the block.
  product::Zone zone;
  // Its passes, [first, end).
  film::PassBatch passes{};

  // Whether the block holds no pass of any image tile.
  [[nodiscard]] bool IsEmpty() const {
    return zone.IsEmpty() || passes.IsEmpty();
  }

  // The passes of every image tile of the block, added up.
  [[nodiscard]] base::quantity::ImageTilePassTotal ImageTilePasses() const {
    return IsEmpty() ? base::quantity::ImageTilePassTotal()
                     : base::quantity::ImageTilePassTotal(
                           static_cast<std::uint64_t>(zone.size().Value()) *
                           passes.size().Value());
  }
};

// The passes a device renders of a block before it looks at what else it has
// to do: whether the host asks for its film, and whether the run stops. A CPU
// thread renders an image tile, and a GPU a whole zone, in steps of 16 passes
// (docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md). The
// sampler spreads its samples evenly over each group of 16 passes, so a step
// holds whole groups. Each step is long enough that the checks between two
// steps cost nothing next to it, and short enough that a copy of the film
// waits little for it: 16 passes of an image tile of 16 × 16 pixels are 4,096
// paths.
inline constexpr base::quantity::PassCount kStepPasses(16);

// The end of the step that starts at `pass`, of passes that end at `end`: the
// multiple of kStepPasses after `pass`, or `end` when it comes first.
[[nodiscard]] inline base::quantity::PassIndex StepEnd(
    base::quantity::PassIndex pass, base::quantity::PassIndex end) {
  const std::uint32_t step = kStepPasses.Value();
  const std::uint32_t next = ((pass.Value() / step) + 1) * step;
  return std::min(base::quantity::PassIndex(next), end);
}

// What a device does just before its feed makes it wait for passes. See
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

// What a device that stepped aside does once PassFeed::AwaitChange returns.
enum class AfterRefusal : std::uint8_t {
  // The passes at hand changed, or the devices that take did. The device
  // sizes its batch again.
  kLookAgain,
  // The device leaves the product, as it does with no feed.
  kLeave,
};

// Where a render node's devices take passes, in place of the counter's own
// number, as the file description says. The feed cuts each batch from a block
// it holds, a range of consecutive passes. The blocks come in no order of their
// pass numbers. The functions with a body here suit a feed that never waits.
class PassFeed {
 public:
  PassFeed() = default;
  PassFeed(const PassFeed&) = delete;
  PassFeed& operator=(const PassFeed&) = delete;
  PassFeed(PassFeed&&) = delete;
  PassFeed& operator=(PassFeed&&) = delete;
  virtual ~PassFeed() = default;

  // Takes the next `size` consecutive passes. Gives fewer at the end of a
  // block, and none when the feed has no pass to give: for good, or for now
  // (IsOver). It may wait for a block to arrive. That is between two batches,
  // outside the hot path. Callable from any thread: no two calls return the
  // same pass.
  [[nodiscard]] virtual film::PassBatch Take(
      base::quantity::PassCount size) = 0;

  // Takes as Take does. Before it waits for a block, it calls `idle` on the
  // calling thread, with no lock held, then looks again. A feed that never
  // waits just calls Take.
  [[nodiscard]] virtual film::PassBatch TakeOrIdle(
      base::quantity::PassCount size, FeedIdle& /*idle*/) {
    return Take(size);
  }

  // Takes a zone of the next block: its first image tiles, as many as
  // `limit` lets, with every pass of the block. A device of image tiles takes
  // its work so, and renders each image tile of the zone through all the
  // passes (docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md).
  // It gives an empty block, and waits, as TakeOrIdle does. A feed that holds
  // no zones gives its passes as passes of `image`, the whole image.
  [[nodiscard]] virtual Block TakeBlock(product::Zone image,
                                        const ZoneLimit& /*limit*/,
                                        FeedIdle& idle) {
    return {
        .zone = image,
        .passes = TakeOrIdle(base::quantity::PassCount(
                                 std::numeric_limits<std::uint32_t>::max()),
                             idle),
    };
  }
  // Takes a zone of the next block, as TakeBlock does, when the feed holds one
  // at hand. Never waits, and gives an empty block otherwise. A feed that does
  // not say gives none.
  [[nodiscard]] virtual Block TryTakeBlock(const ZoneLimit& /*limit*/) {
    return {};
  }
  // The work the feed holds, which TakeBlock would give at once: the passes
  // of the image tiles of its blocks. None for a feed that does not say.
  [[nodiscard]] virtual base::quantity::ImageTilePassTotal WorkAtHand() const {
    return {};
  }
  // Whether no pass will ever come from the feed again, once a Take gave none.
  // A render node's feed may give none for now, and give passes later
  // (include/umbra/contract/pass/blocks.h). Its device renders another product
  // meanwhile. The default suits a feed whose first empty Take is also its
  // last.
  [[nodiscard]] virtual bool IsOver() const { return true; }

  // Whether the feed stopped, or its render node leaves: the device gives
  // back the image tiles it renders as soon as it can, and takes nothing more.
  // A feed that does not say never stops.
  [[nodiscard]] virtual bool IsStopping() const { return false; }

  // The passes the feed holds, which Takes would give at once. 0 for a feed
  // that does not say.
  [[nodiscard]] virtual base::quantity::PassCount AtHand() const { return {}; }

  // Whether the feed holds any pass at hand.
  [[nodiscard]] bool HasAtHand() const {
    return AtHand() > base::quantity::PassCount();
  }

  // Has `idle` hand the device film over, then waits until the device may want
  // the passes that it left. A device calls it once it has stepped aside, and
  // left the passes at hand to faster devices
  // (include/umbra/contract/pass/takers.h). A feed that never waits gives
  // kLeave at once. Any other returns once one of these happens:
  // - a block arrives;
  // - the passes at hand run out;
  // - the devices that take change (OnTakersChanged);
  // - the feed ends.
  [[nodiscard]] virtual AfterRefusal AwaitChange(FeedIdle& /*idle*/) {
    return AfterRefusal::kLeave;
  }

  // Says that the devices that take from the feed changed: one left, or
  // stepped aside. A device that waits in AwaitChange looks again. Callable
  // from any thread. A feed that never waits ignores it.
  virtual void OnTakersChanged() {}

  // Says that the counter over this feed is stopped. A Take that waits stops
  // waiting, and gives nothing. Callable from any thread. A feed that never
  // waits ignores it.
  virtual void OnCounterStopped() {}

  // Says that a device rendered the passes of `block`, taken from this feed,
  // into its film. On a render node, the heartbeats count these passes as
  // finished (include/umbra/network/protocol/protocol.h). Called from a
  // device's thread, between two batches or two steps of an image tile. A feed
  // that counts nothing ignores it.
  virtual void Rendered(const Block& /*block*/) {}

  // Whether the feed takes back the passes that a device loses (Lost), so that
  // they are handed out again. A render node's feed does: it sends them back to
  // the coordinator node. A feed that does not ignores Lost.
  [[nodiscard]] virtual bool CanTakeBack() const { return false; }

  // Says that a device failed, and lost `lost`'s passes, taken from this feed:
  // no film of them will come. A feed that takes them back has them handed out
  // again. Called from the device's thread, as its render fails.
  virtual void Lost(const film::LostPasses& /*lost*/) {}
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
