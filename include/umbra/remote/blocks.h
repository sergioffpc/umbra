// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Blocks of passes: how the sample passes of a render product reach the
// devices of a render node, on another machine than the counter they are taken
// from (docs/adr/0022-remote-devices-are-reached-over-tcp.md). This file
// owns the theory of blocks; the counter and its batches are in
// include/umbra/device/pass_counter.h.
//
// On one machine, every device takes batches of passes from one atomic
// counter, a fetch_add of tens of nanoseconds per batch. Across a network,
// that fetch_add becomes a round trip, tens of microseconds or more, and a
// device would wait for it before each batch. So the counter stays on the
// coordinator, and a render node takes a block of passes from it at once, over
// its control connection: a range of consecutive passes [first, end), a
// batch of the counter cut by the same PassCounter::Take the coordinator's
// devices take their batches with, at least one pass, fewer at the end. The
// coordinator's own devices go on taking batches from the same counter, so a
// pass goes either to a batch of the coordinator's or to a block of a render
// node's, never to both. The render node's devices then take their batches from
// the render node's blocks, as they would from the counter: pass s is the same
// computation on any device
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md), so a
// block changes where a pass renders, not what it computes.
//
// The size of a block trades the round trips against the finish. A render node
// asks for its next block while it still holds passes, so that its devices
// never wait for the round trip, and a render node that renders faster asks
// more often, so the load balances itself as the counter does. A block of b
// passes on a render node rendering r passes per second keeps it busy b/r
// seconds: once a render node has measured r, it asks for b = r·T passes, T =
// kBlockTime, enough to hide any round trip of a render farm's network,
// and the machines finish a product within about T of each other, since a
// render node holds at most two blocks when the counter runs out: it has one
// request out at a time, sent while it holds less than a block, so it holds
// that and the block on its way; or, holding nothing, it asks once more
// (see below), and holds the two blocks that answer its requests.
//
// A render node may leave in the middle of a product. Its devices take no more
// batches and finish those they hold, so the passes it rendered are the
// first passes of its blocks, in the order they arrived, and the rest of
// its blocks go back to the coordinator as returned ranges
// (include/umbra/coordinator/pass_ledger.h), which the next block takes
// before new passes. Until the coordinator knows a render node holds nothing,
// some of its passes may still come back, so the coordinator does not end
// the product on a request it cannot answer: it keeps the request until a
// range is returned, or until every pass handed out is reported taken, and
// only then answers it with an empty block. A feed that holds nothing while
// its request waits therefore asks again, saying how many passes its
// devices have taken: all it was given, which tells the coordinator it
// holds none.

#ifndef UMBRA_REMOTE_BLOCKS_H_
#define UMBRA_REMOTE_BLOCKS_H_

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/film.h"
#include "umbra/device/pass_counter.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

// How long a block should keep a render node's devices busy, T: long against a
// round trip of a render farm's network, so that a render node never waits for
// its next block, and short against a product's render, so that the
// machines finish it within about T of each other.
inline constexpr std::chrono::milliseconds kBlockTime{500};

// What a render node's feed does to ask for its next block: send a request for
// `wanted` passes, at least 1, saying that its devices have taken `taken`
// passes of the product so far. Called without the feed's lock held, from
// the thread of a device that takes a batch or of the caller of Start.
using BlockRequester =
    std::function<void(std::uint32_t wanted, std::uint64_t taken)>;

// The render node's side: the blocks the coordinator hands it for one render
// product, which its devices take their batches from (see
// device::PassCounter's constructor from a feed). It asks for a block as
// it starts, then asks for the next whenever the passes it holds fall below
// the size of the block it last asked for, one request at a time. It sizes
// each block from the rate its devices take passes at, measured from one
// request to the next, from its second request on: between its first two,
// every device takes its first batch at once, which is no rate. Its
// requests until then ask for `first_wanted`. When it holds nothing while
// a request awaits its block, it asks once more, with the passes taken
// (see above). Thread-safe.
class BlockFeed final : public device::PassFeed {
 public:
  // A feed that asks through `request` for blocks of `first_wanted` passes,
  // at least 1, until it has measured its devices' rate.
  BlockFeed(std::uint32_t first_wanted, BlockRequester request);

  // Asks for the first block. Call it once, before the devices take.
  void Start() UMBRA_EXCLUDES(mutex_);

  // Takes `block`, the answer to its request: its passes go after those it
  // holds, and an empty block ends the feed once they are taken.
  void Give(device::PassBatch block) UMBRA_EXCLUDES(mutex_);

  // Ends the feed at once, dropping what it holds: every Take, those
  // waiting included, gives nothing more, as when the coordinator is gone.
  void Stop() UMBRA_EXCLUDES(mutex_);

  // Ends the feed for a render node that leaves: every Take, those waiting
  // included, gives nothing more, and it asks for no block, but keeps the
  // blocks it holds, for Held to return. A block that arrives after is
  // dropped: the coordinator returns it itself.
  void Leave() UMBRA_EXCLUDES(mutex_);

  // The passes it holds and has not handed out, as ranges in the order
  // their blocks arrived: once it has left, and its devices are done, what
  // the render node returns.
  [[nodiscard]] std::vector<device::PassBatch> Held() const
      UMBRA_EXCLUDES(mutex_);

  // See device::PassFeed: from the first block it holds; when it holds
  // none, waits for one, or for the feed to end.
  [[nodiscard]] device::PassBatch Take(std::uint32_t size) override
      UMBRA_EXCLUDES(mutex_);
  // Take, which has `idle` hand the device's film over before it waits.
  [[nodiscard]] device::PassBatch TakeOrIdle(std::uint32_t size,
                                             device::FeedIdle& idle) override
      UMBRA_EXCLUDES(mutex_);

  // The passes its devices have taken so far.
  [[nodiscard]] std::uint64_t taken() const UMBRA_EXCLUDES(mutex_);

  // The size of the block it would ask for now, from the rate it measured
  // last, or `first_wanted` before it measured one: what the feed of the
  // render node's next product starts from.
  [[nodiscard]] std::uint32_t wanted() const UMBRA_EXCLUDES(mutex_);

 private:
  // Whether the feed still hands out passes.
  enum class State : std::uint8_t {
    // It hands out its blocks, and asks for more.
    kOpen,
    // The coordinator has no pass left for it: it hands out what it holds,
    // then nothing.
    kLast,
    // The render node leaves: it hands out nothing more, and keeps what it
    // holds.
    kLeaving,
    // It hands out nothing more.
    kStopped,
  };

  // A request to send once the lock is released.
  struct Ask {
    // The passes it asks for.
    std::uint32_t wanted = 1;
    // The passes taken so far.
    std::uint64_t taken = 0;
  };

  // What Take does once Next has looked at the blocks.
  enum class Then : std::uint8_t {
    // Return the batch, after sending the request, if any.
    kReturn,
    // Send the request, then look again.
    kAskAgain,
    // Wait for a block, or for the feed to end, then look again.
    kWait,
  };

  // What Next decided, under the lock, for Take to carry out without it.
  struct Step {
    // See Then.
    Then then = Then::kWait;
    // The batch to return under kReturn: empty once the feed has none.
    device::PassBatch batch{.first = 0, .end = 0};
    // The request to send, if any.
    std::optional<Ask> ask;
  };

  // Take, calling `idle`, if any, before its first wait.
  [[nodiscard]] device::PassBatch Taken(std::uint32_t size,
                                        device::FeedIdle* UMBRA_NULLABLE idle)
      UMBRA_EXCLUDES(mutex_);
  // Looks at the blocks for a batch of `size` passes: cuts it from the
  // first block when there is one, and says whether to ask for a block.
  [[nodiscard]] Step Next(std::uint32_t size) UMBRA_REQUIRES(mutex_);
  // The request to send now, if any: when it is open, has no request
  // outstanding, and holds fewer passes than the block it last asked for.
  // Records it as outstanding, with the rate measured since the last.
  [[nodiscard]] std::optional<Ask> Due() UMBRA_REQUIRES(mutex_);
  // The request to send again, if any: when it holds nothing and its
  // request has not been answered, once per request, so that the
  // coordinator learns that it holds nothing.
  [[nodiscard]] std::optional<Ask> Repeat() UMBRA_REQUIRES(mutex_);
  // Takes a batch of `size` passes from its first block, which it holds.
  [[nodiscard]] device::PassBatch TakeFromFront(std::uint32_t size)
      UMBRA_REQUIRES(mutex_);

  // Sends its requests.
  BlockRequester request_;
  // Guards everything below.
  mutable std::mutex mutex_;
  // Woken when a block arrives or the feed ends.
  std::condition_variable_any arrived_;
  // The blocks it holds, the first one partly taken.
  std::deque<device::PassBatch> blocks_ UMBRA_GUARDED_BY(mutex_);
  // The passes of blocks_.
  std::uint64_t held_ UMBRA_GUARDED_BY(mutex_) = 0;
  // See State.
  State state_ UMBRA_GUARDED_BY(mutex_) = State::kOpen;
  // Whether a request awaits its block.
  enum class Asking : std::uint8_t {
    // No request awaits an answer.
    kNo,
    // A request was sent, and its block has not arrived.
    kAwaiting,
    // As kAwaiting, and the feed, holding nothing, has asked again.
    kRepeated,
  };

  // See Asking.
  Asking asking_ UMBRA_GUARDED_BY(mutex_) = Asking::kNo;
  // The passes handed to the devices.
  std::uint64_t taken_ UMBRA_GUARDED_BY(mutex_) = 0;
  // The size of the block asked for last, and of the next while it has
  // measured no rate.
  std::uint32_t wanted_ UMBRA_GUARDED_BY(mutex_);
  // The requests sent so far.
  std::uint32_t requests_ UMBRA_GUARDED_BY(mutex_) = 0;
  // When the last request was sent, and the passes taken then: the start
  // of the rate the next request measures.
  std::chrono::steady_clock::time_point last_request_ UMBRA_GUARDED_BY(mutex_);
  std::uint64_t taken_at_last_request_ UMBRA_GUARDED_BY(mutex_) = 0;
};

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_REMOTE_BLOCKS_H_
