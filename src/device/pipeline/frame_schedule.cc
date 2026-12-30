// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How one frame's schedule moves its devices through its products
// (src/device/pipeline/frame_schedule.h). Steps 2, 3, 4 and 6 of
// src/device/pipeline/frame_render.cc run here.
//
// One mutex guards every slot, and one condition variable tells that something
// changed. A thread that waits looks again at what it waits for each time it
// wakes. That is enough, since a slot changes a few times per product, never
// within a batch.

#include "frame_schedule.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <expected>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/device/pipeline/frame_render.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::pipeline {

using ::umbra::base::core::Error;
using ::umbra::base::quantity::DeviceIndex;
using ::umbra::base::quantity::ProductIndex;

std::expected<void, Error> FrameSchedule::RenderProduct(ProductIndex product,
                                                        DeviceIndex index,
                                                        Device& device) const {
  const ProductRender& render = At(products_, product);
  DeviceRun& run = At(render.runs, index);
  const auto start = std::chrono::steady_clock::now();
  auto rendered = device.Render(*render.frame, *render.passes,
                                At(render.films, index), run.batches);
  run.time += std::chrono::steady_clock::now() - start;
  return rendered;
}

std::vector<ProductIndex> FrameSchedule::TakeOver(
    std::vector<ProductIndex>& back) const {
  std::vector<ProductIndex> over;
  std::erase_if(back, [&](ProductIndex product) {
    const bool is_over = At(products_, product).passes->IsOver();
    if (is_over) {
      over.push_back(product);
    }
    return is_over;
  });
  return over;
}

ProductIndex FrameSchedule::NextBack(std::span<const ProductIndex> back) const {
  const auto held = std::ranges::find_if(back, [&](ProductIndex product) {
    return At(products_, product).passes->HasAtHand();
  });
  return held != back.end() ? *held : back.front();
}

void FrameSchedule::LeaveEach(std::span<const ProductIndex> products,
                              std::optional<ProductIndex> failed) {
  if (products.empty()) {
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  const std::scoped_lock lock(mutex_);
  if (failed.has_value()) {
    slots_.at(failed->Position()).stage = Stage::kFailed;
  }
  for (const ProductIndex product : products) {
    LeaveSlot(slots_.at(product.Position()), At(products_, product), now);
  }
  // Notify under the lock. Once the last device has left, the calling
  // thread may destroy the frame and its condition variable.
  changed_.notify_all();
}

void FrameSchedule::LeaveFailed(ProductIndex product, Failure failure,
                                std::span<const ProductIndex> back) {
  LeaveEach(back);
  // A device that sits out leaves the product as rendered: the others
  // render the passes it lost.
  static_cast<void>(LeaveFrom(
      product,
      failure == Failure::kHalts ? Outcome::kFailed : Outcome::kRendered,
      Left::kEveryProductLeft));
}

void FrameSchedule::LeaveAll() {
  if (!products_.empty()) {
    static_cast<void>(
        LeaveFrom(ProductIndex(), Outcome::kRendered, Left::kEveryProductLeft));
  }
}

void FrameSchedule::Start(ProductIndex product) {
  std::call_once(At(std::span(starts_), product), [this, product] {
    events_->Started(product);
    const std::scoped_lock lock(mutex_);
    slots_.at(product.Position()).stage = Stage::kStarted;
    changed_.notify_all();
  });
}

FrameSchedule::Left FrameSchedule::WhatLeaves(ProductIndex product,
                                              Outcome outcome,
                                              Left every) const {
  // A device that renders the product leaves only that product. A device
  // that stops, or renders none of the frame, leaves every later one too.
  return every == Left::kEveryProductLeft || outcome == Outcome::kFailed ||
                 halted_.load(std::memory_order_acquire) ||
                 At(products_, product).passes->IsStopped()
             ? Left::kEveryProductLeft
             : Left::kOneProduct;
}

void FrameSchedule::LeaveSlot(Slot& slot, const ProductRender& render,
                              std::chrono::steady_clock::time_point now) {
  --slot.left;
  if (slot.left > 0) {
    return;
  }
  slot.returned = now;
  // A counter stopped after every image tile was handed out leaves the
  // product whole. A counter with a feed counts nothing as handed out, so its
  // product then counts as stopped, whole or not.
  if (slot.stage == Stage::kStarted) {
    slot.end = render.passes->IsStopped() &&
                       !render.passes->HasHandedOutEveryImageTile()
                   ? ProductEnd::kStopped
                   : ProductEnd::kRendered;
  } else if (slot.stage == Stage::kFailed) {
    slot.end = ProductEnd::kFailed;
  }
}

FrameSchedule::Left FrameSchedule::LeaveFrom(ProductIndex product,
                                             Outcome outcome, Left every) {
  const Left left = WhatLeaves(product, outcome, every);
  const auto now = std::chrono::steady_clock::now();
  const std::scoped_lock lock(mutex_);
  if (outcome == Outcome::kFailed) {
    slots_.at(product.Position()).stage = Stage::kFailed;
  }
  const std::size_t end =
      left == Left::kEveryProductLeft ? slots_.size() : product.Position() + 1;
  for (ProductIndex each = product; each.Position() < end; ++each) {
    LeaveSlot(slots_.at(each.Position()), At(products_, each), now);
  }
  // Notify under the lock. Once the last device has left, the calling
  // thread may destroy the frame and its condition variable.
  changed_.notify_all();
  return left;
}

void FrameSchedule::Halt() {
  halted_.store(true, std::memory_order_release);
  // Stop under the lock, so no product is finished and its counter destroyed
  // while it stops. A product is finished only once every device left it.
  const std::scoped_lock lock(mutex_);
  for (const auto& [slot, render] : std::views::zip(slots_, products_)) {
    if (slot.left > 0) {
      render.passes->Stop();
    }
  }
  events_->Halted();
}

void FrameSchedule::CountCommitted(DeviceIndex index, Entry entry) {
  const std::scoped_lock lock(mutex_);
  entries_.at(index.Position()) = entry;
  ++committed_;
  changed_.notify_all();
}

FrameSchedule::Entry FrameSchedule::Enter(DeviceIndex index) {
  const std::scoped_lock lock(mutex_);
  std::optional<Entry> entry = entries_.at(index.Position());
  while (!entry.has_value()) {
    changed_.wait(mutex_);
    entry = entries_.at(index.Position());
  }
  ++entered_;
  // Notify under the lock. Once every device has entered a frame with no
  // product, the calling thread may destroy the frame.
  changed_.notify_all();
  return *entry;
}

void FrameSchedule::AwaitEntered() {
  const std::scoped_lock lock(mutex_);
  while (entered_ < devices_) {
    changed_.wait(mutex_);
  }
}

void FrameSchedule::AwaitCommitted() {
  const std::scoped_lock lock(mutex_);
  while (committed_ < devices_) {
    changed_.wait(mutex_);
  }
}

std::optional<FrameSchedule::Entry> FrameSchedule::EntryOf(DeviceIndex index) {
  const std::scoped_lock lock(mutex_);
  return entries_.at(index.Position());
}

FrameSchedule::Stage FrameSchedule::AwaitStart(ProductIndex product) {
  const std::scoped_lock lock(mutex_);
  while (slots_.at(product.Position()).stage == Stage::kWaiting &&
         slots_.at(product.Position()).left > 0) {
    changed_.wait(mutex_);
  }
  return slots_.at(product.Position()).stage;
}

FrameSchedule::Slot FrameSchedule::AwaitLeft(ProductIndex product) {
  const std::scoped_lock lock(mutex_);
  while (slots_.at(product.Position()).left > 0) {
    changed_.wait(mutex_);
  }
  return slots_.at(product.Position());
}

void FrameSchedule::FinishInOrder() {
  for (ProductIndex product; product.Position() < products_.size(); ++product) {
    if (AwaitStart(product) != Stage::kWaiting) {
      events_->Oldest(product);
    }
    const Slot slot = AwaitLeft(product);
    events_->Finished(product, slot.end, slot.returned);
  }
}

}  // namespace umbra::device::pipeline

UMBRA_ASSUME_NONNULL_END
