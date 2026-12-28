// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the threads of a CPU device split the image tiles left at the end of a
// product, and render their parts. src/device/cpu/zone_render.h says why, and
// src/device/cpu/zone_render.cc how the threads share the rest of the work.
//
// A thread whose image tile has passes left, and that finds a thread idle with
// nothing in the queue, splits its image tile at the end of a step. The image
// tile then renders a step at a time, part by part:
//
// 1. The thread that splits it opens its next step, and renders the first
//    part. Each idle thread takes another part of the step.
// 2. A thread that ends its part takes the next part of the step that no
//    thread took, if one is left.
// 3. The thread that ends the step's last part counts the step as rendered.
//    The image tile then holds the step's passes in every pixel.
// 4. It opens the next step, and renders its first part, unless the image tile
//    has no pass left, or the run stops. Then the image tile is let go.
//
// A part's step starts once every part has ended the step before: every
// pixel takes its passes in order, and the parts of a step all start from the
// same passes held. A copy of the film waits for the step to end: the thread
// that ends it pauses, and the film goes with the same passes in every part.
//
//   image tile 3, 4 parts, 3 threads
//   thread 0  │ part 0: 16–31 │ part 3: 16–31 │ part 0: 32–47 │
//   thread 1  │ part 1: 16–31 │               │ part 1: 32–47 │
//   thread 2  │ part 2: 16–31 │               │ part 2: 32–47 │
//                                             ↑ thread 0 ends the step

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>

#include "paths.h"
#include "stages.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/product/image.h"
#include "zone_render.h"
#include "zone_work.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

Took ZoneRender::TakeOpenPart(Slot& slot) {
  for (std::size_t split = 0; split < splits_.size(); ++split) {
    if (TakeNextPart(slot, split) == Took::kPart) {
      return Took::kPart;
    }
  }
  return Took::kNothing;
}

Took ZoneRender::TakeNextPart(Slot& slot, std::size_t split) {
  Split& open = splits_.at(split);
  if (open.use != Split::Use::kUsed || open.next >= open.parts) {
    return Took::kNothing;
  }
  TakePart(slot, split, open.next);
  ++open.next;
  ++open.running;
  ++holding_;
  return Took::kPart;
}

void ZoneRender::TakePart(Slot& slot, std::size_t split, std::uint32_t part) {
  const Split& from = splits_.at(split);
  slot = {
      .tile = from.tile,
      .passes = from.passes,
      .told = from.told,
      .reached = from.reached,
      .split = split,
      .part = SplitPart(state_->inputs.image_tiles.at(from.tile.Position()),
                        base::quantity::ImageTileCount(part)),
      .step = from.step,
  };
}

std::uint64_t ZoneRender::OpenParts() const {
  std::uint64_t open = 0;
  for (const Split& split : splits_) {
    if (split.use == Split::Use::kUsed) {
      open += split.parts - split.next;
    }
  }
  return open;
}

Then ZoneRender::RenderParts(std::unique_lock<std::mutex>& lock, Slot& slot,
                             PathBuffer& paths) {
  for (Took took = Took::kPart; took == Took::kPart;
       took = EndPart(lock, slot)) {
    lock.unlock();
    RenderPart(slot, paths);
    lock.lock();
  }
  return failed_.has_value() ? Then::kLeave : Then::kGoOn;
}

void ZoneRender::RenderPart(const Slot& slot, PathBuffer& paths) {
  const auto start = std::chrono::steady_clock::now();
  // The parts of a step all start from the passes the image tile held before
  // it, which no thread changes until the step ends.
  const base::quantity::PassCount held = held_.at(slot.tile.Position());
  RenderImageTile(
      *state_, paths,
      {
          .image_tile = slot.part,
          .passes = slot.step,
          .counts =
              {
                  .before = base::quantity::SamplesIn(held),
                  .batch = base::quantity::SamplesIn(slot.step.size()),
              },
      },
      film_);
  Schedule();
  Measured(SamplesOf(slot.part, slot.step), start);
}

void ZoneRender::SplitImageTile(Slot& slot) {
  const std::uint32_t parts =
      SplitParts(state_->inputs.image_tiles.at(slot.tile.Position())).Value();
  const auto free = std::ranges::find(splits_, Split::Use::kFree, &Split::use);
  // A split needs a thread idle with nothing in the queue, and more than one
  // part. Otherwise the worker goes on with its image tile whole.
  if (parts < 2 || free == splits_.end() || !blocks_.empty() ||
      active_ >= slots_.size() || failed_.has_value()) {
    starving_.store(false, std::memory_order_relaxed);
    return;
  }
  *free = {
      .use = Split::Use::kUsed,
      .tile = slot.tile,
      .passes = slot.passes,
      .told = slot.told,
      .reached = slot.reached,
      .step = {},
      .parts = parts,
      .next = 0,
      .running = 0,
  };
  // The slot's image tile is the split's now, and the slot holds its first
  // part. It still counts among the holders.
  --holding_;
  OpenStep(slot, static_cast<std::size_t>(free - splits_.begin()));
}

void ZoneRender::OpenStep(Slot& slot, std::size_t split) {
  Split& open = splits_.at(split);
  open.step = {
      .first = open.reached,
      .end = contract::pass::StepEnd(open.reached, open.passes.end),
  };
  open.next = 1;
  open.running = 1;
  ++holding_;
  TakePart(slot, split, 0);
  Spawn();
}

Took ZoneRender::EndPart(std::unique_lock<std::mutex>& lock, Slot& slot) {
  const std::size_t index = slot.split;
  Split& split = splits_.at(index);
  --split.running;
  --holding_;
  slot = {};
  if (failed_.has_value()) {
    if (split.running == 0) {
      FreeSplit(split);
    }
    HandOverIfAllPaused();
    return Took::kNothing;
  }
  // Another part of the step that no thread took: this thread takes it,
  // whatever else is asked, so the step ends.
  if (TakeNextPart(slot, index) == Took::kPart) {
    return Took::kPart;
  }
  if (split.running > 0) {
    // The other parts of the step end it.
    HandOverIfAllPaused();
    return Took::kNothing;
  }
  EndStep(split);
  return AfterStep(lock, slot, index);
}

Took ZoneRender::AfterStep(std::unique_lock<std::mutex>& lock, Slot& slot,
                           std::size_t place) {
  Split& split = splits_.at(place);
  if (split.reached == split.passes.end || counter_->IsStopping()) {
    FreeSplit(split);
    HandOverIfAllPaused();
    return Took::kNothing;
  }
  if (wanted_ == Wanted::kNothing && IsCopyAsked()) {
    wanted_ = Wanted::kCopy;
    called_.store(true, std::memory_order_relaxed);
  }
  if (wanted_ != Wanted::kNothing) {
    // The thread holds the image tile between two steps while the film goes.
    ++holding_;
    Pause(lock);
    --holding_;
    if (failed_.has_value()) {
      FreeSplit(split);
      return Took::kNothing;
    }
  }
  OpenStep(slot, place);
  return Took::kPart;
}

void ZoneRender::EndStep(Split& split) {
  base::quantity::PassCount& held = held_.at(split.tile.Position());
  held += split.step.size();
  split.reached = split.step.end;
  rendered_.fetch_add(split.step.size().Value(), std::memory_order_relaxed);
  counter_->Rendered(
      {
          .zone =
              {
                  .first = split.tile,
                  .end = split.tile + base::quantity::ImageTileCount(1),
              },
          .passes = split.step,
      },
      image_.size());
  split.step = {};
}

void ZoneRender::FreeSplit(Split& split) {
  if (split.reached > split.told) {
    pieces_.push_back({
        .tile = split.tile,
        .passes = {.first = split.told, .end = split.reached},
    });
  }
  busy_.at(split.tile.Position()) = 0;
  split = {};
  // A worker that ended at the image tile, which the split held.
  Spawn();
}

base::quantity::ImageTileCount SplitParts(
    const contract::product::PixelWindow& image_tile) {
  const std::int32_t side = kPartSize;
  const auto across = static_cast<std::uint32_t>(
      (std::max(image_tile.width(), 0) + side - 1) / side);
  const auto down = static_cast<std::uint32_t>(
      (std::max(image_tile.height(), 0) + side - 1) / side);
  return base::quantity::ImageTileCount(across * down);
}

contract::product::PixelWindow SplitPart(
    const contract::product::PixelWindow& image_tile,
    base::quantity::ImageTileCount part) {
  const std::int32_t side = kPartSize;
  const std::int32_t across =
      std::max((std::max(image_tile.width(), 0) + side - 1) / side, 1);
  const auto index = static_cast<std::int32_t>(part.Value());
  const std::int32_t column = image_tile.first.x() + ((index % across) * side);
  const std::int32_t row = image_tile.first.y() + ((index / across) * side);
  return {
      .first = {column, row},
      .end =
          {
              std::min(column + side, image_tile.end.x()),
              std::min(row + side, image_tile.end.y()),
          },
  };
}

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
