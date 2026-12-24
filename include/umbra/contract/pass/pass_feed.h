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

#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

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

  // Whether no pass will ever come from the feed again, once a Take gave none.
  // A render node's feed may give none for now, and give passes later
  // (include/umbra/contract/pass/blocks.h). Its device renders another product
  // meanwhile. The default suits a feed whose first empty Take is also its
  // last.
  [[nodiscard]] virtual bool IsOver() const { return true; }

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

  // Says that a device rendered `batch`, taken from this feed, into its
  // film. On a render node, the heartbeats count these passes as finished
  // (include/umbra/network/protocol/protocol.h). Called from the device's
  // thread, between two batches. A feed that counts nothing ignores it.
  virtual void Rendered(film::PassBatch /*batch*/) {}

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
