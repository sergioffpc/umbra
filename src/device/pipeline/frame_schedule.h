// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Where the devices are in one frame's products. The frame pipeline makes one
// FrameSchedule per frame it adds (include/umbra/device/pipeline/frame_render.h
// says what the pipeline is for).
//
// The problem. Each device goes through the products on its own thread, and two
// devices may be on different products. The calling thread has to know when a
// product is finished, that is, when every device has left it for good. Until
// then a device may still write into the product. After that, the calling
// thread may destroy the product, and no device may touch it.
//
// The solution. The schedule keeps one slot per product. A slot holds how many
// devices have not left the product yet, and its stage: whether a device has
// started or failed it. For two devices and two products:
//
//   what happens                       slot of 0     slot of 1
//   the frame is added                 2, waiting    2, waiting
//   cpu0 starts product 0              2, started    2, waiting
//   cpu1 finds no pass left, leaves    1, started    2, waiting
//   cpu1 starts product 1              1, started    2, started
//   cpu0 ends its last batch, leaves   0, started    2, started
//                                      finished
//
// The device that brings a slot to 0 is the last one. It says how the product
// ended, and wakes the calling thread.
//
// A device that stops early leaves every later product too, without starting
// it. So each slot always comes down to 0, and the calling thread never waits
// for a device that does not come.
//
// The frame itself ends the same way. When the last device has left the last
// product, the calling thread may destroy the whole schedule. So a device
// touches nothing of the frame after it leaves its last product.
//
// How a device goes through a frame, step by step, is in
// src/device/pipeline/frame_render.cc.

#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/device/pipeline/frame_render.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::pipeline {

// The element of `items` at `index`, a product's or a device's, within them.
template <typename T, typename Index>
T& At(std::span<T> items, Index index) {
  return items.subspan(index.Position(), 1).front();
}

// What a device's failed render does to the render.
enum class Failure : std::uint8_t {
  // The render halts.
  kHalts,
  // The device sits out the rest of the run, and the others render on.
  kSitsOut,
};

// The schedule of one frame. Every device's thread and the calling thread share
// it. The devices call RenderOn, Enter, CountCommitted, EntryOf and LeaveAll,
// and a device whose render fails calls AwaitCommitted. The calling thread
// calls the Await members and FinishInOrder.
class FrameSchedule {
 public:
  // The schedule of `products` on `devices` devices, which tells `events`.
  // The products and the events outlive the schedule.
  FrameSchedule(
      std::span<const ProductRender> products UMBRA_LIFETIME_CAPTURE_BY_THIS,
      ProductEvents& events UMBRA_LIFETIME_CAPTURE_BY_THIS, std::size_t devices)
      : products_(products),
        events_(&events),
        devices_(devices),
        starts_(products.size()),
        slots_(products.size(),
               Slot{
                   .left = devices,
                   .stage = Stage::kWaiting,
                   .end = ProductEnd::kNotStarted,
                   .returned = {},
               }),
        entries_(devices, std::nullopt) {}

  // What a device does in the frame once its commit is done.
  enum class Entry : std::uint8_t {
    // Renders its products.
    kRenders,
    // Leaves every product unstarted. The render is halted, the commit
    // failed, or the frame does not fit the device.
    kLeaves,
    // Does nothing, because the frame has no product.
    kNothing,
  };

  // The events that the frame tells.
  [[nodiscard]] ProductEvents& events() const { return *events_; }
  // Whether the frame has a product for the devices to render.
  [[nodiscard]] bool HasProducts() const { return !products_.empty(); }

  // Has `device`, the `index`th, render the frame:
  // 1. It renders the products in order.
  // 2. It goes back to each product that got no pass for now, but is not over
  //    (contract::pass::ImageTileCounter::IsOver). It renders the passes given
  //    later, until every product is over.
  //
  // It stops early once the frame is halted, or once the device fails. A device
  // that fails calls `fail` with its error and the ProductRender it failed.
  // `fail` keeps the error and halts the render, or has the device sit out, and
  // says which (Failure). It does so before the device leaves the product: as
  // soon as the last device has left, the calling thread may finish the frame
  // and read the errors kept.
  template <typename Fail>
  void RenderOn(base::quantity::DeviceIndex index, Device& device,
                const Fail& fail) UMBRA_EXCLUDES(mutex_);

  // One device that has started no product of the frame leaves every one. The
  // render is halted, its commit failed, or the frame does not fit it. LeaveAll
  // does not ask whether the frame is halted: the device may have read that the
  // render is halted before the halt reached this frame.
  void LeaveAll() UMBRA_EXCLUDES(mutex_);

  // Halts the frame. No device starts another product, and the counter of every
  // product not finished stops. Halt leaves the finished products alone,
  // because their renders, counters included, may be gone. Any thread may call
  // it, once or more.
  void Halt() UMBRA_EXCLUDES(mutex_);

  // Records that the `index`th device has committed the frame, or never will.
  // The device then does `entry` in the frame.
  void CountCommitted(base::quantity::DeviceIndex index, Entry entry)
      UMBRA_EXCLUDES(mutex_);

  // Waits until every device has committed the frame, or never will.
  void AwaitCommitted() UMBRA_EXCLUDES(mutex_);

  // The entry of the `index`th device, once it has counted its commit. It is
  // empty before.
  [[nodiscard]] std::optional<Entry> EntryOf(base::quantity::DeviceIndex index)
      UMBRA_EXCLUDES(mutex_);

  // Waits until the `index`th device has counted its commit, and returns its
  // entry. The device's rendering thread calls it. The call is the last
  // touch of a frame with no product.
  [[nodiscard]] Entry Enter(base::quantity::DeviceIndex index)
      UMBRA_EXCLUDES(mutex_);

  // Waits until every device has entered the frame.
  void AwaitEntered() UMBRA_EXCLUDES(mutex_);

  // Takes the products in order on the calling thread. It tells the events that
  // each product is the oldest, once a device has started it. Then it tells
  // them that the product is finished, once every device has left it.
  void FinishInOrder() UMBRA_EXCLUDES(mutex_);

 private:
  // Whether a device has started a product, and failed it.
  enum class Stage : std::uint8_t {
    // No device has started the product.
    kWaiting,
    // A device has started the product.
    kStarted,
    // A device has failed the product.
    kFailed,
  };

  // Where a product is, under the lock.
  struct Slot {
    // The devices that have not left the product yet.
    std::size_t left = 0;
    // See Stage.
    Stage stage = Stage::kWaiting;
    // How the product ended, once the last device left it. It is kStopped
    // only when the counter stopped short of its passes. A halt also stops
    // the counters of products already rendered, which are whole.
    ProductEnd end = ProductEnd::kNotStarted;
    // When the last device left the product.
    std::chrono::steady_clock::time_point returned;
  };

  // How a device's render of a product went.
  enum class Outcome : std::uint8_t { kRendered, kFailed };

  // Which products a device left at once.
  enum class Left : std::uint8_t {
    // The product it rendered. The device takes the next.
    kOneProduct,
    // The product and every one after it. The frame is halted, or the
    // device renders none of it.
    kEveryProductLeft,
  };

  // Has `device`, the `index`th, go back to the products of `back`, in order.
  // The device went on from them while they were not over, so it still counts
  // in their slots. It renders the first that holds passes, or waits in the
  // first. It leaves each product once the product is over. It leaves them all
  // once the frame is halted, or the device fails, as RenderOn says. `back` is
  // empty at the end.
  template <typename Fail>
  void GoBack(base::quantity::DeviceIndex index, Device& device,
              const Fail& fail, std::vector<base::quantity::ProductIndex>& back)
      UMBRA_EXCLUDES(mutex_);
  // Takes out of `back` the products whose feeds are over, in order.
  [[nodiscard]] std::vector<base::quantity::ProductIndex> TakeOver(
      std::vector<base::quantity::ProductIndex>& back) const;
  // The product of `back`, not empty, that a device goes back to. It is the
  // first whose feed holds passes, or else the first, to wait in.
  [[nodiscard]] base::quantity::ProductIndex NextBack(
      std::span<const base::quantity::ProductIndex> back) const;
  // One device whose render of `product` went as `failure` leaves it, every
  // later product, and the products of `back`. Only a render that halts
  // marks `product` failed.
  void LeaveFailed(base::quantity::ProductIndex product, Failure failure,
                   std::span<const base::quantity::ProductIndex> back)
      UMBRA_EXCLUDES(mutex_);
  // One device leaves each product of `products`, and only those. The
  // product `failed` of the frame, if any, is marked failed. With no
  // products it touches nothing of the frame, which may be gone.
  void LeaveEach(std::span<const base::quantity::ProductIndex> products,
                 std::optional<base::quantity::ProductIndex> failed =
                     std::nullopt) UMBRA_EXCLUDES(mutex_);
  // Has `device`, the `index`th, render the started `product` into its
  // film, and records the run. The time adds to the device's earlier
  // renders of the product, if it came back to it.
  [[nodiscard]] std::expected<void, base::core::Error> RenderProduct(
      base::quantity::ProductIndex product, base::quantity::DeviceIndex index,
      Device& device) const;
  // Whether the frame is halted, or `render`'s counter stopped. No device
  // starts the product then.
  [[nodiscard]] bool IsHalted(const ProductRender& render) const {
    return halted_.load(std::memory_order_acquire) ||
           render.passes->IsStopped();
  }
  // Starts `product`, unless a device has started it already. It returns
  // once the product has started.
  void Start(base::quantity::ProductIndex product) UMBRA_EXCLUDES(mutex_);
  // One device leaves `product`, whose render went as `outcome`. It leaves the
  // later ones too when it failed, the frame is halted, or `every` says so.
  [[nodiscard]] Left LeaveFrom(base::quantity::ProductIndex product,
                               Outcome outcome, Left every = Left::kOneProduct)
      UMBRA_EXCLUDES(mutex_);
  // What a device leaves of `product` on, as LeaveFrom.
  [[nodiscard]] Left WhatLeaves(base::quantity::ProductIndex product,
                                Outcome outcome, Left every) const;
  // Counts one device fewer on `slot`, the slot of `render`, at `now`. The
  // last device to leave ends the product then.
  static void LeaveSlot(Slot& slot, const ProductRender& render,
                        std::chrono::steady_clock::time_point now);
  // Waits until `product` has started, or every device has left it. It
  // returns the product's stage then.
  [[nodiscard]] Stage AwaitStart(base::quantity::ProductIndex product)
      UMBRA_EXCLUDES(mutex_);
  // Waits until every device has left `product`, and returns its slot then.
  [[nodiscard]] Slot AwaitLeft(base::quantity::ProductIndex product)
      UMBRA_EXCLUDES(mutex_);

  // The products, events and device count that the constructor gave.
  std::span<const ProductRender> products_;
  ProductEvents* events_;
  std::size_t devices_;
  // Each product's start, once.
  std::vector<std::once_flag> starts_;
  // Whether the frame is halted. Halt sets it before it stops the counters. So
  // a device may find the frame halted while its product's counter still runs.
  // Either one keeps the device from starting a product (IsHalted).
  std::atomic<bool> halted_{false};
  // Guards the slots, the devices committed and their entries. Halt stops the
  // products' counters and tells the events under it. So it comes before the
  // locks of a counter's feed (include/umbra/contract/pass/pass_feed.h), and
  // before those that ProductEvents::Halted takes: on a render node, the lock
  // of the frame's guidance (src/network/service/node_guidance.h).
  std::mutex mutex_;
  // Woken whenever a slot or the devices committed change.
  std::condition_variable_any changed_;
  // One slot per product, in the products' order.
  std::vector<Slot> slots_ UMBRA_GUARDED_BY(mutex_);
  // The devices that have committed the frame, or never will.
  std::size_t committed_ UMBRA_GUARDED_BY(mutex_) = 0;
  // Each device's entry, in the devices' order, once it has counted its commit.
  std::vector<std::optional<Entry>> entries_ UMBRA_GUARDED_BY(mutex_);
  // The devices that have entered the frame.
  std::size_t entered_ UMBRA_GUARDED_BY(mutex_) = 0;
};

template <typename Fail>
void FrameSchedule::RenderOn(base::quantity::DeviceIndex index, Device& device,
                             const Fail& fail) {
  // Read once. The frame may be gone once the device leaves its last product.
  const std::span<const ProductRender> products = products_;
  // The products left with feeds not over, in order. It is off the hot path.
  std::vector<base::quantity::ProductIndex> back;
  for (base::quantity::ProductIndex product;
       product.Position() < products.size(); ++product) {
    const ProductRender& render = At(products, product);
    if (IsHalted(render)) {
      LeaveEach(back);
      static_cast<void>(LeaveFrom(product, Outcome::kRendered));
      return;
    }
    Start(product);
    auto rendered = RenderProduct(product, index, device);
    if (!rendered.has_value()) {
      LeaveFailed(product, fail(std::move(rendered.error()), render), back);
      return;
    }
    if (!render.passes->IsOver() && !IsHalted(render)) {
      back.push_back(product);
      continue;
    }
    // The products of `back` keep the frame while the device is on them.
    if (LeaveFrom(product, Outcome::kRendered) == Left::kEveryProductLeft) {
      LeaveEach(back);
      return;
    }
  }
  GoBack(index, device, fail, back);
}

template <typename Fail>
void FrameSchedule::GoBack(base::quantity::DeviceIndex index, Device& device,
                           const Fail& fail,
                           std::vector<base::quantity::ProductIndex>& back) {
  while (!back.empty()) {
    if (halted_.load(std::memory_order_acquire)) {
      LeaveEach(std::exchange(back, {}));
      return;
    }
    const std::vector<base::quantity::ProductIndex> over = TakeOver(back);
    if (back.empty()) {
      // The last leave. The frame may be gone after it.
      LeaveEach(over);
      return;
    }
    LeaveEach(over);
    const base::quantity::ProductIndex product = NextBack(back);
    auto rendered = RenderProduct(product, index, device);
    if (!rendered.has_value()) {
      const Failure failure =
          fail(std::move(rendered.error()), At(products_, product));
      LeaveEach(std::exchange(back, {}), failure == Failure::kHalts
                                             ? std::optional(product)
                                             : std::nullopt);
      return;
    }
  }
}

}  // namespace umbra::device::pipeline

UMBRA_ASSUME_NONNULL_END
