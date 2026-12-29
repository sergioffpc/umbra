// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the threads of a CPU device share the zones it takes.
// src/device/cpu/zone_render.h explains zones, image tiles, steps and parts.
//
// How the device renders:
//
// 1. RenderZones sets the count plane of the device film to 0: no pixel holds a
//    sample of the product yet. The device joins the devices that take zones
//    of the product (contract::pass::Taker).
// 2. The device's own thread takes a zone from the counter (TakeZone), as
//    large as contract::pass::ZoneSize says, and may wait for it. Before it
//    waits, it has the film handed over. When the size gives no zone, the
//    device steps aside, and leaves the zones at hand to faster devices. The
//    zones lie in a queue, in the order the device took them.
// 3. It starts a worker, a task of the device's arena, for each image tile and
//    part of the queue, up to one per thread of the arena. Then it runs
//    workers too, until none is left. Back to step 2.
// 4. A worker takes, under the device's lock, a part of a split image tile
//    that no thread took, or else the next image tile of the queue. When it
//    takes the last image tile of the queue, it takes the next zone, if the
//    feed has one at hand (TryTakeZone), and starts workers for it. So the
//    threads find the next image tile there when they finish theirs. When
//    nothing is left to take, the worker ends, and the device has an idle
//    thread. No thread of the arena waits for a zone, so other work of the
//    process can run on it.
// 5. The worker renders its image tile step by step, without the lock. Each
//    step adds to the mean of the image tile's pixels, weighed by the samples
//    they held before. After each step, it counts the passes rendered, and
//    asks the film schedule, at most once each kScheduleInterval. The device
//    times its steps, and sizes its next zones by that time.
// 6. A worker whose image tile has passes left, and that finds a thread idle
//    with nothing in the queue, splits its image tile into parts. Its next
//    step is then rendered part by part, by every thread that takes a part.
//    The thread that ends the last part of a step opens the next step, and
//    renders its first part. So the step of each part starts once every part
//    has ended the step before, and every pixel takes its passes in order.
// 7. When a copy of the film is asked, each worker that renders an image tile
//    pauses at the end of its step. The last one to pause hands the film over,
//    with every pass rendered since the film last went. When the film went by
//    swap and zero, the count plane is set to 0 again. Then the workers go on.
//    No worker starts an image tile while a hand-over is pending: it ends, and
//    the hand-over starts workers again. A worker that ends a part takes the
//    other parts of its step first, and the worker that ends the step pauses.
//    So every part of a split image tile holds the same passes when the film
//    goes.
// 8. When the counter stops, a worker gives its image tile back at the end of
//    its step, and the parts of a split image tile end their step first. Once
//    the counter has no zone left, the workers end as they finish their image
//    tiles.
// 9. RenderZones gives the film to the host a last time
//    (contract::film::FilmHandOff::AtTheEnd).
//
// Two zones of one image tile may hold different passes, as a resumed product
// does. An image tile is rendered by one thread at a time, or part by part, so
// each pixel and the count of passes of each image tile have one writer at a
// time. A worker whose next image tile is in a thread's hands ends, and a
// worker starts again once that thread lets it go.

#include "zone_render.h"

#include <oneapi/tbb/task_arena.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "paths.h"
#include "render.h"
#include "stages.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_hand_off.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/takers.h"
#include "umbra/contract/pass/zone_size.h"
#include "umbra/contract/product/film_schedule.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"
#include "zone_work.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {
namespace {

// How often, at most, the workers ask the film schedule whether a copy of the
// film is due. The schedule takes a lock, which every thread would otherwise
// take after every step.
constexpr std::chrono::milliseconds kScheduleInterval(10);

// The passes of `pieces`, image tile by image tile. Image tiles in a row that
// hold as many passes make one zone, and the pieces of one image tile add up.
// Sorts `pieces`.
contract::film::ZonePasses PassesOf(std::vector<Piece>& pieces) {
  std::ranges::sort(pieces, {}, [](const Piece& piece) {
    return std::pair(piece.tile.Value(), piece.passes.first.Value());
  });
  contract::film::ZonePasses passes;
  for (std::size_t first = 0; first < pieces.size();) {
    std::size_t end = first + 1;
    while (end < pieces.size() &&
           pieces.at(end).tile ==
               pieces.at(end - 1).tile + base::quantity::ImageTileCount(1) &&
           pieces.at(end).passes.size() == pieces.at(first).passes.size()) {
      ++end;
    }
    passes.Add(
        {
            .first = pieces.at(first).tile,
            .end = pieces.at(end - 1).tile + base::quantity::ImageTileCount(1),
        },
        pieces.at(first).passes.size());
    first = end;
  }
  return passes;
}

}  // namespace

ZoneRender::ZoneRender(RenderState& state,
                       const contract::product::FrameParameters& frame,
                       const BatchSource& passes,
                       contract::film::HostFilm& host)
    : state_(&state),
      frame_(&frame),
      counter_(passes.counter),
      log_(passes.log),
      size_(&state.zone_size),
      image_{
          .first = base::quantity::ImageTileIndex(0),
          .end = base::quantity::ImageTileIndex(0) +
                 base::quantity::ImageTileCount(static_cast<std::uint32_t>(
                     state.inputs.image_tiles.size())),
      },
      film_(state.film.planes),
      hand_off_(frame, state.inputs.layout, host),
      copy_{&state},
      slots_(static_cast<std::size_t>(tbb::this_task_arena::max_concurrency())),
      splits_(slots_.size()),
      held_(state.inputs.image_tiles.size()),
      busy_(state.inputs.image_tiles.size()) {
  pieces_.reserve(state.inputs.image_tiles.size() + slots_.size());
  size_->Begin();
  counter_->Join(taking_, size_->ImageTilePassTime());
  Restart();
}

std::expected<void, base::core::Error> ZoneRender::Run() {
  // Run lets go of the mutex by hand while the workers run. So the analysis
  // of the lock can follow it.
  const std::scoped_lock lock(mutex_);
  while (!failed_.has_value() && !counter_->IsStopping()) {
    if (queue_.empty() && fetching_ == Fetching::kOver) {
      break;
    }
    if (queue_.empty()) {
      Fetch();
      continue;
    }
    Spawn();
    mutex_.unlock();
    workers_.wait();
    mutex_.lock();
  }
  // The device leaves the takers: the others may now take what it left.
  taking_.reset();
  if (failed_.has_value()) {
    return std::unexpected(*failed_);
  }
  return {};
}

std::expected<void, base::core::Error> ZoneRender::End() {
  const std::scoped_lock lock(mutex_);
  hand_off_.Add(TakePieces());
  return hand_off_.AtTheEnd(copy_);
}

void ZoneRender::Lose() {
  const std::scoped_lock lock(mutex_);
  hand_off_.Add(TakePieces());
  counter_->Lose(hand_off_.Lost());
}

void ZoneRender::Work() {
  PathBuffer& paths = PathsOfThisThread(*state_);
  const std::scoped_lock lock(mutex_);
  Slot& slot = slots_.at(
      static_cast<std::size_t>(tbb::this_task_arena::current_thread_index()));
  while (TakeWork(slot) != Took::kNothing) {
    if (Hold(slot, paths) == Then::kLeave) {
      break;
    }
  }
  if (!failed_.has_value() && !counter_->IsStopping() &&
      wanted_ == Wanted::kNothing && queue_.empty()) {
    starving_.store(true, std::memory_order_relaxed);
  }
  --active_;
}

Then ZoneRender::Hold(Slot& slot, PathBuffer& paths) {
  while (slot.split == kNoSplit) {
    mutex_.unlock();
    const Then then = Render(slot, paths);
    mutex_.lock();
    if (then != Then::kSplit) {
      Release(slot);
      return then;
    }
    // The slot holds the image tile's first part once it splits, and the
    // whole image tile still when it does not.
    SplitImageTile(slot);
  }
  return RenderParts(slot, paths);
}

Took ZoneRender::TakeWork(Slot& slot) {
  if (failed_.has_value()) {
    return Took::kNothing;
  }
  // The parts of a step go first, even while the workers are called: a
  // split image tile ends its step before the film goes, or the run stops.
  if (TakeOpenPart(slot) == Took::kPart) {
    return Took::kPart;
  }
  if (counter_->IsStopping() || wanted_ != Wanted::kNothing) {
    return Took::kNothing;
  }
  if (queue_.empty() && fetching_ == Fetching::kNo) {
    TryTakeZone();
  }
  return queue_.empty() ? Took::kNothing : StartImageTile(slot);
}

Took ZoneRender::StartImageTile(Slot& slot) {
  const contract::pass::TakenZone& taken = queue_.front();
  const base::quantity::ImageTileIndex tile = taken.zone.first + started_;
  std::uint8_t& busy = busy_.at(tile.Position());
  if (busy != 0) {
    return Took::kNothing;
  }
  busy = 1;
  ++holding_;
  slot = {
      .tile = tile,
      .passes = taken.passes,
      .told = taken.passes.first,
      .reached = taken.passes.first,
      .split = kNoSplit,
      .part = {},
      .step = {},
  };
  started_ += base::quantity::ImageTileCount(1);
  if (started_ == taken.zone.size()) {
    queue_.pop_front();
    started_ = {};
  }
  // The last image tile of the queue: the next zone comes now, when the
  // feed has one at hand, so that the threads find it as they finish.
  if (queue_.empty() && fetching_ == Fetching::kNo) {
    TryTakeZone();
  }
  // Nothing is left in the queue for the threads that are idle: the image
  // tiles that threads hold split at the end of their step.
  if (queue_.empty() && active_ < slots_.size()) {
    starving_.store(true, std::memory_order_relaxed);
  }
  Spawn();
  return Took::kImageTile;
}

void ZoneRender::Fetch() {
  fetching_ = Fetching::kYes;
  Idle idle(*this);
  const contract::pass::TakenZone taken = TakeZone(idle);
  if (const auto began = idle.began(); began.has_value()) {
    log_->Waited(std::chrono::steady_clock::now() - *began);
  }
  fetching_ = taken.IsEmpty() ? Fetching::kOver : Fetching::kNo;
  Queue(taken);
}

contract::pass::TakenZone ZoneRender::TakeZone(Idle& idle) {
  while (true) {
    contract::pass::ZoneLimit limit = Limit();
    if (limit.IsNone() &&
        Taking().StepAside() == contract::pass::Aside::kLast) {
      // The last device that takes has no other to leave the zones to.
      limit = {};
    }
    mutex_.unlock();
    if (!limit.IsNone()) {
      const contract::pass::TakenZone taken =
          counter_->TakeZone(image_, limit, idle);
      mutex_.lock();
      return taken;
    }
    const contract::pass::AfterRefusal after = counter_->AwaitChange(idle);
    mutex_.lock();
    if (after == contract::pass::AfterRefusal::kLeave || failed_.has_value()) {
      return {};
    }
    Taking().StepBack(size_->ImageTilePassTime());
  }
}

void ZoneRender::TryTakeZone() {
  const contract::pass::ZoneLimit limit = Limit();
  if (!limit.IsNone()) {
    Queue(counter_->TryTakeZone(image_, limit));
  }
}

contract::pass::Taker& ZoneRender::Taking() {
  UMBRA_ASSERT(taking_.has_value(),
               "the device takes zones from its construction until Run ends, "
               "and only Run and its workers ask for its Taker");
  return *taking_;
}

contract::pass::ZoneLimit ZoneRender::Limit() {
  Measure();
  return size_->Next({
      .left = counter_->WorkAtHand(image_),
      .devices = counter_->takers(),
      .others = Taking().Others(),
  });
}

void ZoneRender::Measure() {
  const std::uint64_t samples =
      measured_samples_.exchange(0, std::memory_order_relaxed);
  const std::int64_t ticks =
      measured_ticks_.exchange(0, std::memory_order_relaxed);
  if (samples > 0) {
    // The threads render side by side: the device renders the samples in
    // the time of its threads over their number.
    size_->Rendered(base::quantity::SampleTotal(samples),
                    std::chrono::duration<double>(
                        std::chrono::steady_clock::duration(ticks)) /
                        static_cast<double>(slots_.size()));
  }
  const std::optional<std::chrono::duration<double>> time =
      size_->ImageTilePassTime();
  Taking().Publish(time);
  if (time.has_value()) {
    std::uint64_t queued = 0;
    for (const contract::pass::TakenZone& taken : queue_) {
      queued += taken.ImageTilePasses().Value();
    }
    Taking().RendersUntil(
        std::chrono::steady_clock::now() +
        std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            *time * static_cast<double>(queued)));
  }
}

void ZoneRender::Queue(const contract::pass::TakenZone& taken) {
  if (taken.IsEmpty()) {
    return;
  }
  UMBRA_ASSERT(taken.zone.end <= image_.end,
               "a taken's zone lies in the image: the coordinator node cuts "
               "the zones of the image of kImageTileSize, as the device does");
  hand_off_.Taking(contract::film::ZonePasses(taken.zone, taken.passes.size()));
  queue_.push_back(taken);
  starving_.store(false, std::memory_order_relaxed);
}

void ZoneRender::Spawn() {
  if (failed_.has_value()) {
    return;
  }
  const std::uint64_t parts = OpenParts();
  const std::uint64_t image_tiles =
      wanted_ == Wanted::kNothing ? ImageTilesLeft() : 0;
  for (std::uint64_t left = parts + image_tiles;
       left > 0 && active_ < slots_.size(); --left) {
    ++active_;
    workers_.run([this] { Work(); });
  }
}

std::uint64_t ZoneRender::ImageTilesLeft() const {
  std::uint64_t left = 0;
  for (const contract::pass::TakenZone& taken : queue_) {
    left += taken.zone.size().Value();
  }
  return left - started_.Value();
}

void ZoneRender::Idle::BeforeWait() {
  began_ = std::chrono::steady_clock::now();
  render_->log_->WaitBegan(*began_);
  const std::scoped_lock lock(render_->mutex_);
  if (render_->failed_.has_value()) {
    return;
  }
  render_->wanted_ = Wanted::kIdle;
  render_->called_.store(true, std::memory_order_relaxed);
  render_->HandOver();
}

Then ZoneRender::Render(Slot& slot, PathBuffer& paths) {
  while (slot.reached < slot.passes.end) {
    RenderStep(slot, paths);
    Schedule();
    if (IsCalled() && AtStepEnd() == Then::kLeave) {
      return Then::kLeave;
    }
    if (slot.reached < slot.passes.end && IsStarving()) {
      return Then::kSplit;
    }
  }
  return Then::kGoOn;
}

void ZoneRender::RenderStep(Slot& slot, PathBuffer& paths) {
  const auto start = std::chrono::steady_clock::now();
  const contract::film::PassBatch passes{
      .first = slot.reached,
      .end = contract::pass::StepEnd(slot.reached, slot.passes.end),
  };
  base::quantity::PassCount& held = HeldOf(slot.tile);
  const contract::product::PixelWindow& image_tile =
      state_->inputs.image_tiles.at(slot.tile.Position());
  RenderImageTile(*state_, paths,
                  {
                      .image_tile = image_tile,
                      .passes = passes,
                      .counts =
                          {
                              .before = base::quantity::SamplesIn(held),
                              .batch = base::quantity::SamplesIn(passes.size()),
                          },
                  },
                  film_);
  held += passes.size();
  slot.reached = passes.end;
  rendered_.fetch_add(passes.size().Value(), std::memory_order_relaxed);
  counter_->Rendered(
      {
          .zone =
              {
                  .first = slot.tile,
                  .end = slot.tile + base::quantity::ImageTileCount(1),
              },
          .passes = passes,
      },
      image_.size());
  Measured(SamplesOf(image_tile, passes), start);
}

void ZoneRender::Measured(std::uint64_t samples,
                          std::chrono::steady_clock::time_point start) {
  measured_samples_.fetch_add(samples, std::memory_order_relaxed);
  measured_ticks_.fetch_add((std::chrono::steady_clock::now() - start).count(),
                            std::memory_order_relaxed);
}

bool ZoneRender::IsCalled() const {
  return called_.load(std::memory_order_relaxed) || IsCopyAsked() ||
         counter_->IsStopping();
}

Then ZoneRender::AtStepEnd() {
  const std::scoped_lock lock(mutex_);
  if (failed_.has_value() || counter_->IsStopping()) {
    return Then::kLeave;
  }
  if (wanted_ == Wanted::kNothing && IsCopyAsked()) {
    wanted_ = Wanted::kCopy;
    called_.store(true, std::memory_order_relaxed);
  }
  if (wanted_ != Wanted::kNothing) {
    Pause();
  }
  return failed_.has_value() ? Then::kLeave : Then::kGoOn;
}

void ZoneRender::Pause() {
  ++paused_;
  const std::uint64_t round = round_;
  HandOverIfAllPaused();
  // ready_ waits through a std::unique_lock, which the analysis of the lock
  // does not follow. So the unique lock adopts the mutex, which the worker
  // holds, for the wait alone, and lets go of it without unlocking it. The
  // worker holds the mutex before and after, as the analysis reads it.
  std::unique_lock waiting(mutex_, std::adopt_lock);
  while (round_ == round && !failed_.has_value()) {
    ready_.wait(waiting);
  }
  static_cast<void>(waiting.release());
  --paused_;
}

void ZoneRender::HandOverIfAllPaused() {
  if (wanted_ != Wanted::kNothing && paused_ == holding_) {
    HandOver();
  }
}

void ZoneRender::HandOver() {
  hand_off_.Add(TakePieces());
  std::expected<void, base::core::Error> handed;
  if (wanted_ == Wanted::kCopy) {
    answered_.store(frame_->copies->generation().Value(),
                    std::memory_order_relaxed);
    handed = hand_off_.Answer(copy_);
  } else {
    handed = hand_off_.BeforeWait(copy_);
  }
  if (!handed.has_value()) {
    Fail(handed.error());
  } else if (hand_off_.IsEmpty()) {
    Restart();
  }
  wanted_ = Wanted::kNothing;
  called_.store(failed_.has_value(), std::memory_order_relaxed);
  ++round_;
  ready_.notify_all();
  // The workers that ended while the hand-over was pending.
  Spawn();
}

contract::film::ZonePasses ZoneRender::TakePieces() {
  for (Slot& slot : slots_) {
    if (slot.split == kNoSplit && slot.reached > slot.told) {
      pieces_.push_back({
          .tile = slot.tile,
          .passes = {.first = slot.told, .end = slot.reached},
      });
      slot.told = slot.reached;
    }
  }
  // Every part of a split image tile has ended its step when the film goes.
  for (Split& split : splits_) {
    if (split.use == Split::Use::kUsed && split.reached > split.told) {
      pieces_.push_back({
          .tile = split.tile,
          .passes = {.first = split.told, .end = split.reached},
      });
      split.told = split.reached;
    }
  }
  contract::film::ZonePasses passes = PassesOf(pieces_);
  pieces_.clear();
  return passes;
}

void ZoneRender::Release(Slot& slot) {
  if (slot.reached > slot.told) {
    pieces_.push_back({
        .tile = slot.tile,
        .passes = {.first = slot.told, .end = slot.reached},
    });
  }
  busy_.at(slot.tile.Position()) = 0;
  slot = {};
  --holding_;
  // A hand-over that waited for this worker to pause needs it no more.
  HandOverIfAllPaused();
  // A worker that ended at the image tile, which this one held.
  Spawn();
}

void ZoneRender::Schedule() {
  if (frame_->partial_films == nullptr) {
    return;
  }
  const std::int64_t now =
      std::chrono::steady_clock::now().time_since_epoch().count();
  std::int64_t next = next_schedule_.load(std::memory_order_relaxed);
  if (now < next ||
      !next_schedule_.compare_exchange_strong(
          next,
          now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                    kScheduleInterval)
                    .count(),
          std::memory_order_relaxed)) {
    return;
  }
  AskSchedule();
}

bool ZoneRender::IsCopyAsked() const {
  return frame_->copies != nullptr &&
         frame_->copies->generation().Value() !=
             answered_.load(std::memory_order_relaxed);
}

void ZoneRender::Fail(const base::core::Error& error) {
  if (!failed_.has_value()) {
    failed_ = error;
  }
  called_.store(true, std::memory_order_relaxed);
  ready_.notify_all();
}

void ZoneRender::Restart() {
  const auto pixels =
      static_cast<std::size_t>(state_->inputs.layout.pixels.Value());
  std::ranges::fill(film_.first(std::min(pixels, film_.size())), 0.0F);
  std::ranges::fill(held_, base::quantity::PassCount());
}

std::expected<void, base::core::Error> RenderZones(
    RenderState& state, const contract::product::FrameParameters& frame,
    const BatchSource& passes, contract::film::HostFilm& host) {
  passes.log->Allocate();
  const auto start = std::chrono::steady_clock::now();
  ZoneRender render(state, frame, passes, host);
  std::expected<void, base::core::Error> result = render.Run();
  passes.log->Dropped(base::quantity::SampleTotal(TakeDropped(state)));
  passes.log->Traced(TakeRays(state));
  const std::uint64_t image_tiles = state.inputs.image_tiles.size();
  // The device's passes, as passes of the whole image, rounded.
  const std::uint64_t rendered =
      image_tiles == 0
          ? 0
          : (render.rendered().Value() + (image_tiles / 2)) / image_tiles;
  passes.log->Record({
      .first = base::quantity::PassIndex(),
      .passes = base::quantity::PassCount(static_cast<std::uint32_t>(rendered)),
      .time = std::chrono::steady_clock::now() - start,
  });
  if (result.has_value()) {
    result = render.End();
  }
  if (!result.has_value()) {
    render.Lose();
  }
  return result;
}

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
