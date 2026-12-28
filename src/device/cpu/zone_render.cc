// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the threads of a CPU device share the blocks it takes.
// src/device/cpu/zone_render.h explains blocks, image tiles and steps.
//
// How the device renders:
//
// 1. RenderZones sets the count plane of the device film to 0: no pixel holds a
//    sample of the product yet.
// 2. The device's own thread takes a block from the counter (TakeBlock), and
//    may wait for it. Before it waits, it has the film handed over. The blocks
//    lie in a queue, in the order the device took them.
// 3. It starts a worker, a task of the device's arena, for each image tile of
//    the queue, up to one per thread of the arena. Then it runs workers too,
//    until none is left. Back to step 2.
// 4. A worker takes the next image tile of the queue, under the device's lock.
//    When it takes the last image tile of the queue, it takes the next block,
//    if the feed has one at hand (TryTakeBlock), and starts workers for it. So
//    the threads find the next image tile there when they finish theirs. When
//    no image tile is left to take, the worker ends. No thread of the arena
//    waits for a block, so other work of the process can run on it.
// 5. The worker renders its image tile step by step, without the lock. Each
//    step adds to the mean of the image tile's pixels, weighed by the samples
//    they held before. After each step, it counts the passes rendered, and
//    asks the film schedule, at most once each kScheduleInterval.
// 6. When a copy of the film is asked, each worker that renders an image tile
//    pauses at the end of its step. The last one to pause hands the film over,
//    with every pass rendered since the film last went. When the film went by
//    swap and zero, the count plane is set to 0 again. Then the workers go on.
//    No worker starts an image tile while a hand-over is pending: it ends, and
//    the hand-over starts workers again.
// 7. When the counter stops, a worker gives its image tile back at the end of
//    its step. Once the counter has no block left, the workers end as they
//    finish their image tiles.
// 8. RenderZones gives the film to the host a last time
//    (contract::film::FilmHandOff::AtTheEnd).
//
// Two blocks of one zone may hold different passes, as a resumed product does.
// An image tile is rendered by one thread at a time, so its pixels and its
// count of passes have one writer. A worker whose next image tile is in a
// thread's hands ends, and a worker starts again once that thread lets it go.

#include "zone_render.h"

#include <oneapi/tbb/task_arena.h>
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
#include <utility>
#include <vector>

#include "paths.h"
#include "render.h"
#include "stages.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_hand_off.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/pass_counter.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/product/film_schedule.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image_tiles.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {
namespace {

// How often, at most, the workers ask the film schedule whether a copy of the
// film is due. The schedule takes a lock, which every thread would otherwise
// take after every step.
constexpr std::chrono::milliseconds kScheduleInterval(10);

// What the workers do at the end of their step, besides rendering.
enum class Wanted : std::uint8_t {
  // Nothing.
  kNothing,
  // They pause, and the film goes as the copy request asks
  // (FilmHandOff::Answer).
  kCopy,
  // They pause, and the film goes before a worker waits for a block
  // (FilmHandOff::BeforeWait).
  kIdle,
};

// What a worker does after its image tile, or after a step.
enum class Then : std::uint8_t {
  // It goes on.
  kGoOn,
  // It leaves: the counter stopped, or the film failed to go.
  kLeave,
};

// Whether a worker took an image tile.
enum class Took : std::uint8_t {
  // It took none: none is left, or the worker has to end.
  kNothing,
  // It took one.
  kImageTile,
};

// The image tile a worker renders, and how far it is.
struct Slot {
  // The image tile's number in the image tile order.
  base::quantity::ImageTileIndex tile;
  // The passes its block asks of it.
  contract::film::PassBatch passes{};
  // The first pass that the hand-off does not know of yet.
  base::quantity::PassIndex told;
  // The next pass to render.
  base::quantity::PassIndex reached;
};

// The passes of an image tile that the hand-off does not know of yet.
struct Piece {
  // The image tile's number.
  base::quantity::ImageTileIndex tile;
  // The passes.
  contract::film::PassBatch passes{};
};

// The passes of `pieces`, image tile by image tile. Image tiles in a row that
// hold the same passes make one zone. Sorts `pieces`.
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
           pieces.at(end).passes.first == pieces.at(first).passes.first &&
           pieces.at(end).passes.end == pieces.at(first).passes.end) {
      ++end;
    }
    passes.Add(
        {
            .first = pieces.at(first).tile,
            .end = pieces.at(end - 1).tile + base::quantity::ImageTileCount(1),
        },
        contract::film::PassRanges{pieces.at(first).passes});
    first = end;
  }
  return passes;
}

// Copies the device film of `state` into the span it is given. The span is
// no larger than the film.
auto CopyOf(const RenderState& state) {
  return [&state](std::span<float> into) {
    std::ranges::copy(std::span(state.film.planes).first(into.size()),
                      into.begin());
    return std::expected<void, base::core::Error>();
  };
}

// The render of one product's blocks on one device, as the file description
// says. It lives for one call of RenderZones.
class ZoneRender {
 public:
  ZoneRender(RenderState& state,
             const contract::product::FrameParameters& frame,
             const BatchSource& passes, contract::film::HostFilm& host);

  // Takes blocks and runs workers on the arena, as steps 2 and 3 say, until
  // the counter has no block left or stops. Fails when the film fails to go.
  [[nodiscard]] std::expected<void, base::core::Error> Run();
  // Gives the film to the host a last time. Called once Run returns.
  [[nodiscard]] std::expected<void, base::core::Error> End();
  // Tells the counter which passes the device lost. Called when Run or End
  // fails.
  void Lose();

  // The passes of image tiles the workers rendered.
  [[nodiscard]] base::quantity::ImageTilePassTotal rendered() const {
    return base::quantity::ImageTilePassTotal(
        rendered_.load(std::memory_order_relaxed));
  }

 private:
  // What the device's thread does before it waits for a block: it has the
  // film handed over. No worker runs then.
  class Idle final : public contract::pass::FeedIdle {
   public:
    explicit Idle(ZoneRender& render) : render_(&render) {}
    void BeforeWait() override;
    // When the thread began to wait, if it did.
    [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> began()
        const {
      return began_;
    }

   private:
    ZoneRender* render_;
    std::optional<std::chrono::steady_clock::time_point> began_;
  };

  // One worker, on the calling thread, as steps 4 to 7 say.
  void Work();
  // Takes the next image tile into `slot`, as step 4 says. It takes none once
  // none is left, or while the worker has to end.
  [[nodiscard]] Took TakeImageTile(Slot& slot);
  // Takes the next image tile of the queue's first block into `slot`, if no
  // thread holds it.
  [[nodiscard]] Took StartImageTile(Slot& slot);
  // Takes the next block from the counter, which may wait, as step 2 says.
  void Fetch(std::unique_lock<std::mutex>& lock);
  // Adds `block` to the queue.
  void Queue(const contract::pass::Block& block);
  // Starts a worker for each image tile of the queue that no worker will
  // take, up to one per thread of the arena.
  void Spawn();
  // The image tiles of the queue that no worker took yet.
  [[nodiscard]] std::uint64_t ImageTilesLeft() const;
  // Renders the image tile of `slot` to its last pass, step by step, as step
  // 4 says. Returns kLeave when the worker has to leave first.
  [[nodiscard]] Then Render(Slot& slot, PathBuffer& paths);
  // Renders the next step of the image tile of `slot`.
  void RenderStep(Slot& slot, PathBuffer& paths);
  // Whether a worker has to look at more than its image tile after its step.
  [[nodiscard]] bool IsCalled() const;
  // What a worker does at the end of a step, when it is called.
  [[nodiscard]] Then AtStepEnd();
  // Pauses the calling worker until the film has gone, as step 5 says.
  void Pause(std::unique_lock<std::mutex>& lock);
  // Hands the film over when every worker that holds an image tile has
  // paused.
  void HandOverIfAllPaused();
  // Hands the film over, as `wanted_` asks.
  void HandOver();
  // The passes rendered that the hand-off does not know of yet. Each slot of
  // an image tile counts them as told after.
  [[nodiscard]] contract::film::ZonePasses TakePieces();
  // Lets go of the image tile of `slot`.
  void LeaveImageTile(Slot& slot);
  // Asks the film schedule, at most once each kScheduleInterval.
  void Schedule();
  // Whether the host asked for a copy that no hand-over answered yet.
  [[nodiscard]] bool IsCopyAsked() const;
  // Records `error`, and has every worker leave.
  void Fail(const base::core::Error& error);
  // Sets the count plane to 0, and each image tile's passes held.
  void Restart();

  // What the render reads and writes.
  RenderState* state_;
  const contract::product::FrameParameters* frame_;
  contract::pass::PassCounter* counter_;
  contract::pass::BatchLog* log_;
  // The zone of the whole image: every image tile of the device.
  contract::product::Zone image_;
  // The device film's planes.
  std::span<float> film_;
  // The hand-off, and how it copies the film.
  contract::film::FilmHandOff hand_off_;
  decltype(CopyOf(std::declval<const RenderState&>())) copy_;

  // The workers, as tasks of the device's arena.
  tbb::task_group workers_;

  // The lock of the fields below, up to the atomics.
  std::mutex mutex_;
  // Wakes the workers that pause for a hand-over.
  std::condition_variable ready_;
  // The blocks taken, and the image tiles of the first that are taken.
  std::deque<contract::pass::Block> blocks_;
  base::quantity::ImageTileCount started_;
  // One slot per thread of the arena, by the thread's index.
  std::vector<Slot> slots_;
  // The passes rendered that the hand-off does not know of yet, of image
  // tiles that no worker holds any more.
  std::vector<Piece> pieces_;
  // For each image tile, the passes its pixels hold in the device film.
  std::vector<base::quantity::PassCount> held_;
  // For each image tile, whether a worker holds it.
  std::vector<std::uint8_t> busy_;
  // The workers started and not ended yet.
  std::size_t active_ = 0;
  // The workers that hold an image tile, and those of them that pause.
  std::size_t holding_ = 0;
  std::size_t paused_ = 0;
  // The hand-overs done.
  std::uint64_t round_ = 0;
  // What the workers do at the end of their step.
  Wanted wanted_ = Wanted::kNothing;
  // Whether the device's thread takes a block from the counter, and whether
  // the counter has none left.
  enum class Taking : std::uint8_t { kNo, kYes, kOver };
  Taking taking_ = Taking::kNo;
  // The failure of a hand-over, if one failed.
  std::optional<base::core::Error> failed_;

  // Whether wanted_ or failed_ calls the workers: read without the lock after
  // every step.
  std::atomic<bool> called_{false};
  // The copy request a hand-over answered last.
  std::atomic<std::uint64_t> answered_{0};
  // When the film schedule may be asked next, in the steady clock's ticks.
  std::atomic<std::int64_t> next_schedule_{0};
  // See rendered().
  std::atomic<std::uint64_t> rendered_{0};
};

ZoneRender::ZoneRender(RenderState& state,
                       const contract::product::FrameParameters& frame,
                       const BatchSource& passes,
                       contract::film::HostFilm& host)
    : state_(&state),
      frame_(&frame),
      counter_(passes.counter),
      log_(passes.log),
      image_{
          .first = base::quantity::ImageTileIndex(0),
          .end = base::quantity::ImageTileIndex(0) +
                 base::quantity::ImageTileCount(static_cast<std::uint32_t>(
                     state.inputs.image_tiles.size())),
      },
      film_(state.film.planes),
      hand_off_(frame, state.inputs.layout, host),
      copy_(CopyOf(state)),
      slots_(static_cast<std::size_t>(tbb::this_task_arena::max_concurrency())),
      held_(state.inputs.image_tiles.size()),
      busy_(state.inputs.image_tiles.size()) {
  pieces_.reserve(state.inputs.image_tiles.size());
  Restart();
}

std::expected<void, base::core::Error> ZoneRender::Run() {
  std::unique_lock lock(mutex_);
  while (!failed_.has_value() && !counter_->IsStopping()) {
    if (blocks_.empty() && taking_ == Taking::kOver) {
      break;
    }
    if (blocks_.empty()) {
      Fetch(lock);
      continue;
    }
    Spawn();
    lock.unlock();
    workers_.wait();
    lock.lock();
  }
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
  Slot& slot = slots_.at(
      static_cast<std::size_t>(tbb::this_task_arena::current_thread_index()));
  PathBuffer& paths = PathsOfThisThread(*state_);
  std::unique_lock lock(mutex_);
  while (TakeImageTile(slot) == Took::kImageTile) {
    lock.unlock();
    const Then then = Render(slot, paths);
    lock.lock();
    LeaveImageTile(slot);
    if (then == Then::kLeave) {
      break;
    }
  }
  --active_;
}

Took ZoneRender::TakeImageTile(Slot& slot) {
  if (failed_.has_value() || counter_->IsStopping() ||
      wanted_ != Wanted::kNothing) {
    return Took::kNothing;
  }
  if (blocks_.empty() && taking_ == Taking::kNo) {
    Queue(counter_->TryTakeBlock(image_));
  }
  return blocks_.empty() ? Took::kNothing : StartImageTile(slot);
}

Took ZoneRender::StartImageTile(Slot& slot) {
  const contract::pass::Block& block = blocks_.front();
  const base::quantity::ImageTileIndex tile = block.zone.first + started_;
  std::uint8_t& busy = busy_.at(tile.Position());
  if (busy != 0) {
    return Took::kNothing;
  }
  busy = 1;
  ++holding_;
  slot = {
      .tile = tile,
      .passes = block.passes,
      .told = block.passes.first,
      .reached = block.passes.first,
  };
  started_ += base::quantity::ImageTileCount(1);
  if (started_ == block.zone.size()) {
    blocks_.pop_front();
    started_ = {};
  }
  // The last image tile of the queue: the next block comes now, when the
  // feed has one at hand, so that the threads find it as they finish.
  if (blocks_.empty() && taking_ == Taking::kNo) {
    Queue(counter_->TryTakeBlock(image_));
  }
  Spawn();
  return Took::kImageTile;
}

void ZoneRender::Fetch(std::unique_lock<std::mutex>& lock) {
  taking_ = Taking::kYes;
  lock.unlock();
  Idle idle(*this);
  const contract::pass::Block block = counter_->TakeBlock(image_, idle);
  if (const auto began = idle.began(); began.has_value()) {
    log_->Waited(std::chrono::steady_clock::now() - *began);
  }
  lock.lock();
  taking_ = block.IsEmpty() ? Taking::kOver : Taking::kNo;
  Queue(block);
}

void ZoneRender::Queue(const contract::pass::Block& block) {
  if (block.IsEmpty()) {
    return;
  }
  UMBRA_ASSERT(block.zone.end <= image_.end,
               "a block's zone lies in the image: the coordinator node cuts "
               "the zones of the image of kImageTileSize, as the device does");
  hand_off_.Taking(contract::film::ZonePasses(
      block.zone, contract::film::PassRanges{block.passes}));
  blocks_.push_back(block);
}

void ZoneRender::Spawn() {
  if (failed_.has_value() || wanted_ != Wanted::kNothing) {
    return;
  }
  for (std::uint64_t left = ImageTilesLeft();
       left > 0 && active_ < slots_.size(); --left) {
    ++active_;
    workers_.run([this] { Work(); });
  }
}

std::uint64_t ZoneRender::ImageTilesLeft() const {
  std::uint64_t left = 0;
  for (const contract::pass::Block& block : blocks_) {
    left += block.zone.size().Value();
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
  }
  return Then::kGoOn;
}

void ZoneRender::RenderStep(Slot& slot, PathBuffer& paths) {
  const contract::film::PassBatch passes{
      .first = slot.reached,
      .end = StepEnd(slot.reached, slot.passes.end),
  };
  base::quantity::PassCount& held = held_.at(slot.tile.Position());
  RenderImageTile(
      *state_, paths,
      {
          .image_tile = state_->inputs.image_tiles.at(slot.tile.Position()),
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
}

bool ZoneRender::IsCalled() const {
  return called_.load(std::memory_order_relaxed) || IsCopyAsked() ||
         counter_->IsStopping();
}

Then ZoneRender::AtStepEnd() {
  std::unique_lock lock(mutex_);
  if (failed_.has_value() || counter_->IsStopping()) {
    return Then::kLeave;
  }
  if (wanted_ == Wanted::kNothing && IsCopyAsked()) {
    wanted_ = Wanted::kCopy;
    called_.store(true, std::memory_order_relaxed);
  }
  if (wanted_ != Wanted::kNothing) {
    Pause(lock);
  }
  return failed_.has_value() ? Then::kLeave : Then::kGoOn;
}

void ZoneRender::Pause(std::unique_lock<std::mutex>& lock) {
  ++paused_;
  const std::uint64_t round = round_;
  HandOverIfAllPaused();
  ready_.wait(lock,
              [this, round] { return round_ != round || failed_.has_value(); });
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
    if (slot.reached > slot.told) {
      pieces_.push_back({
          .tile = slot.tile,
          .passes = {.first = slot.told, .end = slot.reached},
      });
      slot.told = slot.reached;
    }
  }
  contract::film::ZonePasses passes = PassesOf(pieces_);
  pieces_.clear();
  return passes;
}

void ZoneRender::LeaveImageTile(Slot& slot) {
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
  hand_off_.Schedule();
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

}  // namespace

base::quantity::PassIndex StepEnd(base::quantity::PassIndex pass,
                                  base::quantity::PassIndex end) {
  const std::uint32_t step = kStepPasses.Value();
  const std::uint32_t next = ((pass.Value() / step) + 1) * step;
  return std::min(base::quantity::PassIndex(next), end);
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
