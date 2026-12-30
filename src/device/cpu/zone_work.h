// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The state that the threads of a CPU device share while they render the
// zones of a product, as src/device/cpu/zone_render.h says. The threads take
// image tiles from the zones the device holds, and parts of the image tiles
// that they split at the end of a product. src/device/cpu/zone_render.cc takes
// the zones and renders their image tiles, and
// src/device/cpu/split_image_tiles.cc splits image tiles and renders their
// parts.

#pragma once

#include <oneapi/tbb/task_group.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

#include "paths.h"
#include "render.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_hand_off.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/takers.h"
#include "umbra/contract/pass/zone_feed.h"
#include "umbra/contract/pass/zone_size.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// What the workers do at the end of their step, besides rendering.
enum class Wanted : std::uint8_t {
  // Nothing.
  kNothing,
  // They pause, and the film goes as the copy request asks
  // (FilmHandOff::Answer).
  kCopy,
  // They pause, and the film goes before a worker waits for a zone
  // (FilmHandOff::BeforeWait).
  kIdle,
};

// What a worker does after its image tile, or after a step.
enum class Then : std::uint8_t {
  // It goes on.
  kGoOn,
  // It splits its image tile: a thread is idle.
  kSplit,
  // It leaves: the counter stopped, or the film failed to go.
  kLeave,
};

// What a worker took.
enum class Took : std::uint8_t {
  // Nothing: nothing is left, or the worker has to end.
  kNothing,
  // An image tile, whole.
  kImageTile,
  // A part of a split image tile, for one step.
  kPart,
};

// No split image tile.
inline constexpr std::size_t kNoSplit = static_cast<std::size_t>(-1);

// The image tile a worker renders, and how far it is.
struct Slot {
  // The image tile's number in the image tile order.
  base::quantity::ImageTileIndex tile;
  // The passes its zone asks of it.
  contract::film::PassBatch passes{};
  // The first pass that the hand-off does not know of yet.
  base::quantity::PassIndex told;
  // The next pass to render.
  base::quantity::PassIndex reached;
  // The split image tile whose part the worker renders, by its place in
  // ZoneRender::splits_, or kNoSplit for a whole image tile.
  std::size_t split = kNoSplit;
  // The pixels of the part, and its step, when `split` names one.
  contract::product::PixelWindow part;
  contract::film::PassBatch step{};
};

// An image tile split into parts, which threads render a step at a time. Its
// passes are told and reached for all of its parts: a part's step starts once
// every part has ended the step before.
struct Split {
  // Whether a split image tile holds the entry.
  enum class Use : std::uint8_t { kFree, kUsed };
  Use use = Use::kFree;
  // The image tile, and the passes its zone asks of it.
  base::quantity::ImageTileIndex tile;
  contract::film::PassBatch passes{};
  // The first pass that the hand-off does not know of yet, and the first pass
  // that not every part has rendered: the step's first.
  base::quantity::PassIndex told;
  base::quantity::PassIndex reached;
  // The passes of the step that the parts render now. Empty between steps.
  contract::film::PassBatch step{};
  // The parts of the image tile, the next part of the step that no thread
  // took, and those that threads render now.
  std::uint32_t parts = 0;
  std::uint32_t next = 0;
  std::uint32_t running = 0;
};

// The passes of an image tile that the hand-off does not know of yet.
struct Piece {
  // The image tile's number.
  base::quantity::ImageTileIndex tile;
  // The passes.
  contract::film::PassBatch passes{};
};

// Copies the device film of `state` into the span it is given. The span is
// no larger than the film.
struct FilmCopy {
  // The render state whose film it copies.
  const RenderState* state;

  std::expected<void, base::core::Error> operator()(
      std::span<float> into) const {
    std::ranges::copy(std::span(state->film.planes).first(into.size()),
                      into.begin());
    return {};
  }
};

// The samples of `passes` over the pixels of `window`.
inline std::uint64_t SamplesOf(const contract::product::PixelWindow& window,
                               contract::film::PassBatch passes) {
  return static_cast<std::uint64_t>(std::max(window.width(), 0)) *
         static_cast<std::uint64_t>(std::max(window.height(), 0)) *
         passes.size().Value();
}

// The render of one product's zones on one device, as the file description
// says. It lives for one call of RenderZones.
class ZoneRender {
 public:
  ZoneRender(RenderState& state,
             const contract::product::FrameParameters& frame,
             const BatchSource& passes, contract::film::HostFilm& host);

  // Takes zones and runs workers on the arena, as steps 2 and 3 say, until
  // the counter has no zone left or stops. Fails when the film fails to go.
  [[nodiscard]] std::expected<void, base::core::Error> Run()
      UMBRA_EXCLUDES(mutex_);
  // Gives the film to the host a last time. Called once Run returns.
  [[nodiscard]] std::expected<void, base::core::Error> End()
      UMBRA_EXCLUDES(mutex_);
  // Tells the counter which passes the device lost. Called when Run or End
  // fails.
  void Lose() UMBRA_EXCLUDES(mutex_);

  // The passes of image tiles the workers rendered.
  [[nodiscard]] base::quantity::ImageTilePassTotal rendered() const {
    return base::quantity::ImageTilePassTotal(
        rendered_.load(std::memory_order_relaxed));
  }

 private:
  // What the device's thread does before it waits for a zone: it has the
  // film handed over. No worker runs then.
  class Idle final : public contract::pass::FeedIdle {
   public:
    explicit Idle(ZoneRender& render) : render_(&render) {}
    void BeforeWait() override UMBRA_EXCLUDES(render_->mutex_);
    // When the thread began to wait, if it did.
    [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> began()
        const {
      return began_;
    }

   private:
    ZoneRender* render_;
    std::optional<std::chrono::steady_clock::time_point> began_;
  };

  // One worker, on the calling thread, as steps 4 to 8 say.
  void Work() UMBRA_EXCLUDES(mutex_);
  // Renders what `slot` holds, and what it takes on from there, until it
  // holds nothing. Returns kLeave when the worker has to leave. It lets go of
  // the lock while it renders a step.
  [[nodiscard]] Then Hold(Slot& slot, PathBuffer& paths) UMBRA_REQUIRES(mutex_);
  // Takes a part, or else the next image tile, into `slot`, as step 4 says.
  [[nodiscard]] Took TakeWork(Slot& slot) UMBRA_REQUIRES(mutex_);
  // Takes the next image tile of the queue's first zone into `slot`, if no
  // thread holds it.
  [[nodiscard]] Took StartImageTile(Slot& slot) UMBRA_REQUIRES(mutex_);
  // Takes a part of a split image tile that no thread took into `slot`.
  [[nodiscard]] Took TakeOpenPart(Slot& slot) UMBRA_REQUIRES(mutex_);
  // Takes the next part of the step of split `split` that no thread took, if
  // one is left, into `slot`.
  [[nodiscard]] Took TakeNextPart(Slot& slot, std::size_t split)
      UMBRA_REQUIRES(mutex_);
  // Takes part `part` of the step of split `split` into `slot`.
  void TakePart(Slot& slot, std::size_t split, std::uint32_t part)
      UMBRA_REQUIRES(mutex_);
  // Takes the next zone from the counter, which may wait, as step 2 says.
  void Fetch() UMBRA_REQUIRES(mutex_);
  // The zone that the device takes next, from the counter, which may wait.
  // Steps aside while the size gives none. It lets go of the lock while it
  // asks the counter.
  [[nodiscard]] contract::pass::TakenZone TakeZone(Idle& idle)
      UMBRA_REQUIRES(mutex_);
  // Takes the next zone, when one is at hand and the size gives one.
  void TryTakeZone() UMBRA_REQUIRES(mutex_);
  // The size of the next zone, from the device's time, which the steps
  // measured, and what the counter and the other devices show.
  [[nodiscard]] contract::pass::ZoneLimit Limit() UMBRA_REQUIRES(mutex_);
  // The device among those that take zones of the product, while Run runs.
  [[nodiscard]] contract::pass::Taker& Taking() UMBRA_REQUIRES(mutex_);
  // Folds the steps measured since the last call into the device's time,
  // and shows it to the other devices with the end of its queue.
  void Measure() UMBRA_REQUIRES(mutex_);
  // Adds `taken` to the queue.
  void Queue(const contract::pass::TakenZone& taken) UMBRA_REQUIRES(mutex_);
  // Starts a worker for each image tile and part of the queue that no worker
  // will take, up to one per thread of the arena.
  void Spawn() UMBRA_REQUIRES(mutex_);
  // The image tiles of the queue that no worker took yet.
  [[nodiscard]] std::uint64_t ImageTilesLeft() const UMBRA_REQUIRES(mutex_);
  // The parts of split image tiles that no worker took yet.
  [[nodiscard]] std::uint64_t OpenParts() const UMBRA_REQUIRES(mutex_);
  // Renders the image tile of `slot` to its last pass, step by step, as step
  // 5 says. Returns kLeave when the worker has to leave first, and kSplit
  // when it is to split the image tile. It runs without the lock, and takes
  // it at the end of a step only when the worker is called (IsCalled).
  [[nodiscard]] Then Render(Slot& slot, PathBuffer& paths)
      UMBRA_EXCLUDES(mutex_);
  // Renders the next step of the image tile of `slot`.
  void RenderStep(Slot& slot, PathBuffer& paths);
  // The passes that the pixels of image tile `tile` hold in the device film,
  // for the worker that renders the image tile or a part of it. The worker
  // holds no lock, and held_ says why that is sound.
  [[nodiscard]] base::quantity::PassCount& HeldOf(
      base::quantity::ImageTileIndex tile)
      UMBRA_LIFETIMEBOUND UMBRA_NO_THREAD_SAFETY_ANALYSIS {
    return held_.at(tile.Position());
  }
  // Renders the part of `slot`, and the parts it takes on from there, until
  // it holds none. Returns kLeave when the worker has to leave. It lets go of
  // the lock while it renders a part.
  [[nodiscard]] Then RenderParts(Slot& slot, PathBuffer& paths)
      UMBRA_REQUIRES(mutex_);
  // Renders the step of the part of `slot`.
  void RenderPart(const Slot& slot, PathBuffer& paths);
  // Counts `samples` rendered in the time since `start`, which sizes the
  // zones.
  void Measured(std::uint64_t samples,
                std::chrono::steady_clock::time_point start);
  // Whether a thread is idle while the queue is empty, read without the lock.
  [[nodiscard]] bool IsStarving() const {
    return starving_.load(std::memory_order_relaxed);
  }
  // Splits the image tile of `slot`, which has passes left, as step 6 says,
  // when a thread is idle and the image tile has more than one part. The
  // slot then holds the image tile's first part.
  void SplitImageTile(Slot& slot) UMBRA_REQUIRES(mutex_);
  // What the worker of `slot` does once it ended its part, as steps 6 to 8
  // say. Returns kPart when the slot holds a part again.
  [[nodiscard]] Took EndPart(Slot& slot) UMBRA_REQUIRES(mutex_);
  // What the worker that ended the step of the split at `place` does next: it
  // lets the image tile go, or pauses for a hand-over, and opens the next step.
  // Returns kPart when `slot` then holds the step's first part.
  [[nodiscard]] Took AfterStep(Slot& slot, std::size_t place)
      UMBRA_REQUIRES(mutex_);
  // Counts the step of `split` as rendered by every part.
  void EndStep(Split& split) UMBRA_REQUIRES(mutex_);
  // Opens the next step of `split`, and takes its first part into `slot`.
  void OpenStep(Slot& slot, std::size_t split) UMBRA_REQUIRES(mutex_);
  // Lets go of split `split`, whose passes the hand-off then learns of.
  void FreeSplit(Split& split) UMBRA_REQUIRES(mutex_);
  // Whether a worker has to look at more than its image tile after its step.
  [[nodiscard]] bool IsCalled() const;
  // What a worker does at the end of a step, when it is called.
  [[nodiscard]] Then AtStepEnd() UMBRA_EXCLUDES(mutex_);
  // Pauses the calling worker until the film has gone, as step 7 says. It
  // lets go of the lock while it waits.
  void Pause() UMBRA_REQUIRES(mutex_);
  // Hands the film over when every worker that holds an image tile has
  // paused.
  void HandOverIfAllPaused() UMBRA_REQUIRES(mutex_);
  // Hands the film over, as `wanted_` asks.
  void HandOver() UMBRA_REQUIRES(mutex_);
  // The passes rendered that the hand-off does not know of yet. Each slot of
  // an image tile, and each split image tile, counts them as told after.
  [[nodiscard]] contract::film::ZonePasses TakePieces() UMBRA_REQUIRES(mutex_);
  // Lets go of the image tile or the part of `slot`.
  void Release(Slot& slot) UMBRA_REQUIRES(mutex_);
  // Asks the film schedule, at most once each kScheduleInterval.
  void Schedule();
  // Has the hand-off ask the film schedule, for a worker that holds no lock.
  // hand_off_ says why that is sound.
  void AskSchedule() const UMBRA_NO_THREAD_SAFETY_ANALYSIS {
    hand_off_.Schedule();
  }
  // Whether the host asked for a copy that no hand-over answered yet.
  [[nodiscard]] bool IsCopyAsked() const;
  // Records `error`, and has every worker leave.
  void Fail(const base::core::Error& error) UMBRA_REQUIRES(mutex_);
  // Sets the count plane to 0, and each image tile's passes held.
  void Restart() UMBRA_REQUIRES(mutex_);

  // What the render reads and writes.
  RenderState* state_;
  const contract::product::FrameParameters* frame_;
  contract::pass::ImageTileCounter* counter_;
  contract::pass::BatchLog* log_;
  contract::pass::ZoneSize* size_;
  // The device among those that take zones of the product, until it leaves
  // them as Run ends.
  std::optional<contract::pass::Taker> taking_ UMBRA_GUARDED_BY(mutex_);
  // The zone of the whole image: every image tile of the device.
  contract::product::Zone image_;
  // The device film's planes. The workers write them without the lock, each
  // the pixels of the image tile or the part that it holds. A hand-over
  // copies them or sets them to 0 under the lock (HandOver, Restart), while
  // no worker renders a step, as slots_ says.
  std::span<float> film_;
  // The hand-off. The lock guards the passes it tracks. A worker calls its
  // Schedule without the lock, after a step (AskSchedule). That is sound:
  // Schedule reads only the frame's parameters, which nothing writes while
  // the device renders, and calls the frame's film schedule, which any
  // thread of a device may call
  // (include/umbra/contract/product/film_schedule.h).
  contract::film::FilmHandOff hand_off_ UMBRA_GUARDED_BY(mutex_);
  // How the hand-off copies the film.
  FilmCopy copy_;

  // The workers, as tasks of the device's arena.
  tbb::task_group workers_;

  // Guards taking_ and hand_off_ above, and the fields below, up to the
  // atomics. A worker lets go of it while it renders a step, and the device's
  // thread while it waits for a zone or for the workers.
  //
  // It is the first lock that a thread of the device takes. Under it, a
  // thread takes a zone that the feed has at hand, tells the other devices
  // how far it is, and hands the film over. So it comes before the locks of
  // the counter's feed (include/umbra/contract/pass/pass_feed.h), which on a
  // render node are those of src/network/service/frame_feeds.h and of its
  // outbox (include/umbra/network/service/outbox.h), and before the host
  // film's (include/umbra/contract/film/host_film.h).
  std::mutex mutex_;
  // Wakes the workers that pause for a hand-over.
  std::condition_variable ready_;
  // The zones taken, and the image tiles of the first that are taken.
  std::deque<contract::pass::TakenZone> queue_ UMBRA_GUARDED_BY(mutex_);
  base::quantity::ImageTileCount started_ UMBRA_GUARDED_BY(mutex_);
  // One slot per thread of the arena, by the thread's index. The lock guards
  // the vector, whose size never changes. A worker reads and writes its own
  // slot without the lock while it renders a step, through the reference
  // that it took under the lock (Work). That is sound: another thread reads
  // or writes a slot only under the lock, in a hand-over, and only while no
  // worker renders a step. A worker hands over once every worker that holds
  // an image tile or a part has paused or let go, which each does under the
  // lock. The device's thread hands over before it waits for a zone and
  // after Run, once the workers have ended (workers_.wait). So the lock
  // orders what a worker wrote before what the other thread reads.
  std::vector<Slot> slots_ UMBRA_GUARDED_BY(mutex_);
  // The split image tiles, at most one per thread of the arena.
  std::vector<Split> splits_ UMBRA_GUARDED_BY(mutex_);
  // The passes rendered that the hand-off does not know of yet, of image
  // tiles that no worker holds any more.
  std::vector<Piece> pieces_ UMBRA_GUARDED_BY(mutex_);
  // For each image tile, the passes its pixels hold in the device film. The
  // lock guards the vector, whose size never changes. A worker reads and
  // writes the entry of its image tile without the lock, at each step
  // (HeldOf). That is sound, because an entry has one writer at a time. An
  // image tile has one holder (busy_), which takes it and lets go of it under
  // the lock. The parts of a split image tile only read the entry during a
  // step, and the thread that ends the step writes it under the lock, once
  // no part of the step runs (EndStep). A hand-over that empties the film
  // sets every entry to 0 under the lock (Restart), while no worker renders
  // a step, as slots_ says.
  std::vector<base::quantity::PassCount> held_ UMBRA_GUARDED_BY(mutex_);
  // For each image tile, whether a worker holds it, or it is split.
  std::vector<std::uint8_t> busy_ UMBRA_GUARDED_BY(mutex_);
  // The workers started and not ended yet.
  std::size_t active_ UMBRA_GUARDED_BY(mutex_) = 0;
  // The workers that hold an image tile or a part, and those of them that
  // pause.
  std::size_t holding_ UMBRA_GUARDED_BY(mutex_) = 0;
  std::size_t paused_ UMBRA_GUARDED_BY(mutex_) = 0;
  // The hand-overs done.
  std::uint64_t round_ UMBRA_GUARDED_BY(mutex_) = 0;
  // What the workers do at the end of their step.
  Wanted wanted_ UMBRA_GUARDED_BY(mutex_) = Wanted::kNothing;
  // Whether the device's thread takes a zone from the counter, and whether
  // the counter has none left.
  enum class Fetching : std::uint8_t { kNo, kYes, kOver };
  Fetching fetching_ UMBRA_GUARDED_BY(mutex_) = Fetching::kNo;
  // The failure of a hand-over, if one failed.
  std::optional<base::core::Error> failed_ UMBRA_GUARDED_BY(mutex_);

  // Whether wanted_ or failed_ calls the workers: read without the lock after
  // every step.
  std::atomic<bool> called_{false};
  // Whether a worker ended with nothing to take, since the last zone queued.
  std::atomic<bool> starving_{false};
  // The copy request a hand-over answered last.
  std::atomic<std::uint64_t> answered_{0};
  // When the film schedule may be asked next, in the steady clock's ticks.
  std::atomic<std::int64_t> next_schedule_{0};
  // See rendered().
  std::atomic<std::uint64_t> rendered_{0};
  // The samples the steps rendered, and the time of the threads that rendered
  // them, in the steady clock's ticks, since Measure last took them.
  std::atomic<std::uint64_t> measured_samples_{0};
  std::atomic<std::int64_t> measured_ticks_{0};
};

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
