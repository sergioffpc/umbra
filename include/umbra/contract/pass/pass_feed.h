// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The feed a render node's devices take their sample passes from
// (docs/adr/0035-only-the-render-node-renders.md). On one machine, the
// devices take a product's passes from its counter
// (include/umbra/contract/pass/pass_counter.h), which owns the theory of
// sample passes. On a render node, the coordinator node counts the passes,
// and a feed hands the devices what it sends. This file owns the interface
// of a feed, and of what a device does before its feed waits.

#pragma once

#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"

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

// What a device does once PassFeed::AwaitChange returns.
enum class AfterRefusal : std::uint8_t {
  // The passes at hand changed, or the devices that take did. The device
  // sizes its batch again.
  kLookAgain,
  // The device leaves the product, as from a counter of its own.
  kLeave,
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
  [[nodiscard]] virtual film::PassBatch Take(
      base::quantity::PassCount size) = 0;

  // Takes as Take does. Before each wait for a block, it calls `idle` on the
  // calling thread, with no lock held, then looks again. A feed that never
  // waits just calls Take.
  [[nodiscard]] virtual film::PassBatch TakeOrIdle(
      base::quantity::PassCount size, FeedIdle& /*idle*/) {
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
  [[nodiscard]] virtual base::quantity::PassCount AtHand() const { return {}; }

  // Whether the feed holds any pass at hand.
  [[nodiscard]] bool HasAtHand() const {
    return AtHand() > base::quantity::PassCount();
  }

  // Has `idle` hand the device film over, then waits until what the device
  // refused may be its own. A device calls it when it leaves the passes at
  // hand to faster devices
  // (docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md).
  // It returns once a block arrives, the passes at hand run out, the
  // devices that take change (OnTakersChanged), or the feed ends. A feed
  // that never waits gives kLeave at once.
  [[nodiscard]] virtual AfterRefusal AwaitChange(FeedIdle& /*idle*/) {
    return AfterRefusal::kLeave;
  }

  // Says that the devices that take from the feed changed: one left, or
  // stepped aside. A device that waits in AwaitChange looks again. Callable
  // from any thread. A feed that never waits ignores it.
  virtual void OnTakersChanged() {}

  // Says that the counter this feed feeds is stopped. A Take that waits
  // stops waiting, and gives nothing. Callable from any thread. A feed that
  // never waits ignores it.
  virtual void OnCounterStopped() {}

  // Says that a device rendered `batch`, taken from this feed, into its
  // film. On a render node, the heartbeats count these passes as finished
  // (include/umbra/network/protocol/protocol.h). Called from the device's
  // thread, between two batches. A feed that counts nothing ignores it.
  virtual void Rendered(film::PassBatch /*batch*/) {}

  // Whether the feed takes back the passes a device loses (Lost), to hand
  // them out again. A render node's feed does: it sends them back to the
  // coordinator node. A feed that does not ignores Lost.
  [[nodiscard]] virtual bool CanTakeBack() const { return false; }

  // Says that a device failed, and lost `lost`'s passes, taken from this
  // feed: no film of them will come. A feed that takes them back hands them
  // out again, to another device. Called from the device's thread, as its
  // render fails.
  virtual void Lost(const film::LostPasses& /*lost*/) {}
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
