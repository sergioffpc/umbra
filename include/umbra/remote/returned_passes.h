// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The passes a coordinator hands out a second time: those of blocks its
// workers returned unrendered as they left, kept beside the product's
// counter (docs/adr/0024-workers-find-their-coordinator-by-mdns.md). This
// file owns the theory of returned ranges; the counter is in
// include/umbra/device/pass_counter.h, and blocks in
// include/umbra/remote/blocks.h.
//
// A worker that leaves in the middle of a product has rendered the first
// passes of its blocks, and the rest of them, blocks still on their way
// included, must be rendered by somebody else: they come back as returned
// ranges. A pass then renders once if it leaves the counter once, and
// leaves again only after coming back unrendered. So the coordinator keeps,
// beside the counter, the ranges returned and not yet taken again, and the
// passes held: those of the blocks taken that are neither counted as
// rendered nor returned, which may still come back.
//
// A block for a worker takes a returned range before new passes, so the
// passes of a worker that left are rendered while the counter still runs.
// The coordinator's own devices take new passes from the counter first,
// with no lock
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md), and
// only once every pass of it is taken do they come here, as what follows the
// counter (PassCounter::ContinueWith): each takes its batches from the
// returned ranges, and leaves the product once there is none, while workers
// may still hold passes of it, for the next product or the next frame
// (docs/adr/0027-devices-run-one-frame-ahead.md). A range returned after
// that is rendered by a worker still on the product, or by a device of the
// coordinator's that comes back for it (HasReturned; see
// src/delegate/frame_render.h). The product's passes are spent once every
// pass of the counter is taken, none is returned and none is held: only
// then can nothing come back.
//
// A worker that fails (include/umbra/remote/liveness.h) sends no film, so
// none of its passes of the product reaches the merge, not even those it
// said it had taken, which were counted into the progress and are held no
// more. All of them come back: the held ones as a leave's do, and the
// counted ones recalled, which the progress keeps counted. A recall comes
// too late once the passes are spent, as when the worker had counted every
// pass it held and the others had finished: nobody takes a pass any more,
// so those passes are lost to the product, which has fewer samples than it
// asks for, and the coordinator warns. The progress
// then counts them twice once they render again, which it shows capped at
// its total (include/umbra/core/progress.h): a display, not the count of
// passes merged, which the films give.
//
// The counter of a local render, and of a worker's devices, has none of
// this: its devices end the product on the first empty batch, without a
// lock.

#ifndef UMBRA_REMOTE_RETURNED_PASSES_H_
#define UMBRA_REMOTE_RETURNED_PASSES_H_

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string_view>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/film.h"
#include "umbra/device/pass_counter.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

// The returned ranges and held passes of one render product, over its
// counter, which the coordinator's Workers makes for the product it renders
// (include/umbra/remote/workers.h) and the counter keeps
// (device::PassCounter::ContinueWith), so that they last until every device
// has left the product. Workers takes its workers' blocks from
// it and returns and counts their passes; the coordinator's devices take
// from it, as a PassFeed, once the counter has no new pass. Every call takes
// its lock, outside the hot path.
class ReturnedPasses final : public device::PassFeed {
 public:
  // The returned passes of `passes`' product, none at first, whose devices
  // wake `woken`, under `woken_mutex`, once they have taken a batch here or
  // found none. `woken_mutex` and `woken` outlive it; `passes` outlives
  // every call made to it, as a counter that keeps it does
  // (device::PassCounter::ContinueWith). The waits on `woken` thus see the
  // passes spent with no polling.
  ReturnedPasses(device::PassCounter& passes UMBRA_LIFETIME_CAPTURE_BY_THIS,
                 std::mutex& woken_mutex UMBRA_LIFETIME_CAPTURE_BY_THIS,
                 std::condition_variable_any& woken
                     UMBRA_LIFETIME_CAPTURE_BY_THIS);

  // Takes a block of `size` passes, at least 1, for a worker: the first
  // passes of a returned range when there is one, else new passes from the
  // counter, as PassCounter::Take cuts them. The block is held until Count
  // and Return account for all of its passes. Empty when no pass is at
  // hand, or once the counter is stopped, which leaves the passes spent
  // only when IsSpent says so: a block held may still come back.
  [[nodiscard]] device::PassBatch TakeBlock(std::uint32_t size)
      UMBRA_EXCLUDES(mutex_);

  // Gives back `range`, passes of a held block that its worker did not
  // render and returned, for the next block or device to take. They are
  // held no more; returning more passes than are held ends the process, as
  // Count. It allocates, outside the hot path.
  void Return(device::PassBatch range) UMBRA_EXCLUDES(mutex_);

  // Gives back `range`, passes counted as rendered by a worker that then
  // failed before its film arrived, for the next block or device to take,
  // as a returned range, unless the passes are spent; gives the passes it
  // gave back. Spent, nobody takes a pass any more, so the range is lost
  // to the product rather than recalled: spent passes stay so (IsSpent).
  // They were held no more, and are not now; the progress keeps them
  // counted. It allocates, outside the hot path.
  [[nodiscard]] std::uint64_t Recall(device::PassBatch range)
      UMBRA_EXCLUDES(mutex_);

  // Counts `passes` that a worker rendered into the counter's progress, and
  // as held no more. Counting more passes than are held is a fault of the
  // caller's accounting, which ends the process with a fatal message.
  void Count(std::uint64_t passes) UMBRA_EXCLUDES(mutex_);

  // Whether no pass is left to hand out, now or later: the counter
  // stopped, or every pass of it taken, none returned, and no block held. It
  // may stop being so only through TakeBlock and Return, which spent passes
  // give nothing to.
  [[nodiscard]] bool IsSpent() const UMBRA_EXCLUDES(mutex_);

  // Whether a block taken now would hold a pass: the counter, not stopped,
  // has new passes left, or a range is returned. A worker moves to a later
  // product only when its own has none.
  [[nodiscard]] bool HasPassAtHand() const UMBRA_EXCLUDES(mutex_);

  // Whether a range is returned and not taken again, the counter not
  // stopped: passes a device must come back to the product for, once it
  // has left it.
  [[nodiscard]] bool HasReturned() const UMBRA_EXCLUDES(mutex_);

  // Holds no block any more: no pass held will come back, as when the
  // workers' render has stopped, so no device waits for one.
  void ForgetHeld() UMBRA_EXCLUDES(mutex_);

  // A device's batch of `size` passes, once every pass of the counter is
  // taken: the first passes of a returned range, and none when no range is
  // returned, whatever blocks are held. Wakes `woken` once it has the batch,
  // or none.
  [[nodiscard]] device::PassBatch Take(std::uint32_t size) override
      UMBRA_EXCLUDES(mutex_);

  // The counter has been stopped (device::PassCounter::Stop): wakes the
  // coordinator's wait, which then finds the passes spent.
  void OnCounterStopped() override UMBRA_EXCLUDES(mutex_);

 private:
  // See IsSpent.
  [[nodiscard]] bool IsSpentLocked() const UMBRA_REQUIRES(mutex_);
  // Takes `passes` off those held, ending the process with a fatal message
  // naming `what` when fewer are held: the accounting has gone wrong, and
  // a pass would be rendered twice or never.
  void Release(std::uint64_t passes, std::string_view what)
      UMBRA_REQUIRES(mutex_);
  // Cuts the first `size` passes, at least 1, from the last returned range,
  // which there is.
  [[nodiscard]] device::PassBatch CutReturned(std::uint32_t size)
      UMBRA_REQUIRES(mutex_);

  // The product's counter, which new passes come from; never null.
  device::PassCounter* passes_;
  // Held while `woken_` is woken, so that the wake cannot fall between a
  // wait's look at the passes and its sleep; never null.
  std::mutex* woken_mutex_;
  // What a device wakes once it has taken its batch here; never null.
  std::condition_variable_any* woken_;
  // Guards the returned ranges and the passes held.
  mutable std::mutex mutex_;
  // The ranges returned and not yet taken again, in no order.
  std::vector<device::PassBatch> returned_ UMBRA_GUARDED_BY(mutex_);
  // The passes of the blocks taken that are neither counted nor returned:
  // those that may still come back.
  std::uint64_t held_ UMBRA_GUARDED_BY(mutex_) = 0;
};

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_REMOTE_RETURNED_PASSES_H_
