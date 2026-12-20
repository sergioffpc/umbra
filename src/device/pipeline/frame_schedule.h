// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Where the devices are in one frame's products. The frame pipeline
// (include/umbra/device/pipeline/frame_render.h) makes one FrameSchedule per
// frame it adds. Each device's thread renders the frame's products through
// it, and the calling thread finishes them through it. How a device goes
// through a frame is told in src/device/pipeline/frame_render.cc.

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
#include "umbra/contract/pass/pass_counter.h"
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

// Where the devices are in one frame's products. Every device's thread and
// the calling thread share it.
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

  // Renders the products in order on `device`, the `index`th, until the
  // frame is halted. Then the device goes back to each product it left whose
  // feed was not over. It renders the passes given later, until every feed
  // is over (contract::pass::PassCounter::IsOver). A device that fails calls
  // `fail` with its error and the ProductRender it failed. `fail` keeps the
  // error and halts the render, or has the device sit out, and says which
  // (Failure). It does so before the device leaves the product it failed.
  // The calling thread may then finish the frame and read the errors kept,
  // as soon as the last device has left.
  template <typename Fail>
  void RenderOn(base::quantity::DeviceIndex index, Device& device,
                const Fail& fail) UMBRA_EXCLUDES(mutex_);

  // One device that has started no product of the frame leaves every one.
  // The render is halted, its commit failed, or the frame does not fit it.
  // It asks nothing of the frame. The device may have read that the render
  // is halted before the halt reached this frame.
  void LeaveAll() UMBRA_EXCLUDES(mutex_);

  // Halts the frame. No device starts another product, and the counter of
  // every product not finished stops. A finished product's render, counter
  // included, may be gone. Any thread may call it, once or more.
  void Halt() UMBRA_EXCLUDES(mutex_);

  // Records that the `index`th device has committed the frame, or never
  // will. The device does `entry` in the frame.
  void CountCommitted(base::quantity::DeviceIndex index, Entry entry)
      UMBRA_EXCLUDES(mutex_);

  // Waits until every device has committed the frame, or never will.
  void AwaitCommitted() UMBRA_EXCLUDES(mutex_);

  // Waits until the `index`th device has counted its commit, and returns its
  // entry. The device's rendering thread calls it. The call is the last
  // touch of a frame with no product.
  [[nodiscard]] Entry Enter(base::quantity::DeviceIndex index)
      UMBRA_EXCLUDES(mutex_);

  // Waits until every device has entered the frame.
  void AwaitEntered() UMBRA_EXCLUDES(mutex_);

  // Takes the products in order on the calling thread. It tells the events
  // that each product is the oldest, once started. Then it tells them that
  // the product is finished, once every device has left it.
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

  // What a device left.
  enum class Left : std::uint8_t {
    // The product it rendered. The device takes the next.
    kOneProduct,
    // The product and every one after it. The frame is halted, or the
    // device renders none of it.
    kEveryProductLeft,
  };

  // Goes back on `device`, the `index`th, to the products of `back`, in
  // order. The device left them with their feeds not over. It renders the
  // first that holds passes, or waits in the first. It leaves each product
  // once the product is over. It leaves them all once the frame is halted,
  // or the device fails, as RenderOn says. It leaves `back` empty.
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
  // Whether the frame is halted. It is set before the counters stop. So a
  // device that sees a counter not stopped yet still sees the halt.
  std::atomic<bool> halted_{false};
  // Guards the slots and the devices committed.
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
