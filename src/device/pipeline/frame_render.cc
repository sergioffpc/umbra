// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The devices render the frames here, one at a time. Each device moves on to
// the next product on its own (include/umbra/device/pipeline/frame_render.h).
//
// 1. One host thread runs per device (OnEachDevice). A thread that
//    the pipeline starts runs them, so the calling thread is free to add and
//    finish the frames. Each device's thread waits for the next frame added.
//    a. Unless the render is halted, the device commits the frame
//       (ProductEvents::Commit).
//    b. The device counts itself committed, with its entry: what it does in
//       the frame. It renders the products, leaves them unstarted, or does
//       nothing in a frame with no product.
//    c. It leaves them unstarted when the render is halted or its commit
//       failed. It does so too when the device ran out of memory, at this
//       commit or an earlier one (kResourceExhausted). The device then sits
//       the frame out, and halts nothing.
//    d. It enters the frame, takes its entry, and does it. It counts its
//       commit before it renders, so the host waits on the commit alone.
// 2. Before each product, a device checks whether the frame is halted or the
//    product's counter stopped. If so, it leaves the product unstarted.
//    Otherwise the first device to reach the product tells the events that it
//    starts, under the product's std::call_once. Every other device waits
//    for that call before it renders. The device renders, reads the clock,
//    and leaves the product.
//    a. A product's render may return with its feed not over
//       (contract::pass::PassCounter::IsOver). On a render node, the feed then
//       gave nothing for now while another feed held passes. The device keeps
//       such a product to go back to, in order, and does not leave it.
//    b. After every product, the device goes back (GoBack). It leaves those
//       now over. It renders the first that holds passes, or else waits in
//       the first. It goes on until none is left.
// 3. A device leaves a product under the frame's lock. It counts one device
//    fewer on the product, and wakes the calling thread under the lock. That
//    thread may destroy the frame as soon as the last device has left. The
//    last device to leave reads the clock as the product's end.
// 4. A device that fails keeps its first error, then halts the render:
//    a. It marks the frame halted, so no device starts another product.
//    b. It stops the counter of every product not finished, so every device
//       finishes the batch it renders.
//    c. It leaves its product failed, and every later product unstarted.
//    Every frame added later is halted as it is added.
// 5. The calling thread finishes the frame's products in order. For each:
//    a. It waits until the product has started or every device has left it.
//    b. It tells the events that the product is the oldest, if it started.
//    c. It waits until every device has left the product.
//    d. It tells the events that the product is finished, and how it ended.
//    Then it waits until every device has entered the frame, the last touch
//    of a frame with no product. It forgets the frame, which no device reads.

#include "umbra/device/pipeline/frame_render.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/thread/thread_setup.h"
#include "umbra/contract/pass/pass_counter.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/device/pipeline/device_threads.h"

namespace umbra::device::pipeline {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::quantity::DeviceIndex;
using ::umbra::base::quantity::ProductIndex;

// The element of `items` at `index`, a product's or a device's, within them.
template <typename T, typename Index>
T& At(std::span<T> items, Index index) {
  return items.subspan(index.Position(), 1).front();
}

// The position of `device` among `devices`.
DeviceIndex IndexOf(std::span<Device* const> devices, const Device& device) {
  return DeviceIndex(static_cast<std::uint32_t>(std::ranges::distance(
      devices.begin(), std::ranges::find(devices, &device))));
}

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
  // `fail`, which keeps its error and halts the render. It does so before it
  // leaves the product it failed. The calling thread may then finish the frame
  // and read the errors kept, as soon as the last device has left.
  template <typename Fail>
  void RenderOn(DeviceIndex index, Device& device, const Fail& fail)
      UMBRA_EXCLUDES(mutex_);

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
  void CountCommitted(DeviceIndex index, Entry entry) UMBRA_EXCLUDES(mutex_);

  // Waits until every device has committed the frame, or never will.
  void AwaitCommitted() UMBRA_EXCLUDES(mutex_);

  // Waits until the `index`th device has counted its commit, and returns its
  // entry. The device's rendering thread calls it. The call is the last
  // touch of a frame with no product.
  [[nodiscard]] Entry Enter(DeviceIndex index) UMBRA_EXCLUDES(mutex_);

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
  void GoBack(DeviceIndex index, Device& device, const Fail& fail,
              std::vector<ProductIndex>& back) UMBRA_EXCLUDES(mutex_);
  // Takes out of `back` the products whose feeds are over, in order.
  [[nodiscard]] std::vector<ProductIndex> TakeOver(
      std::vector<ProductIndex>& back) const;
  // The product of `back`, not empty, that a device goes back to. It is the
  // first whose feed holds passes, or else the first, to wait in.
  [[nodiscard]] ProductIndex NextBack(std::span<const ProductIndex> back) const;
  // One device leaves each product of `products`, and only those. The
  // product `failed` of the frame, if any, is marked failed. With no
  // products it touches nothing of the frame, which may be gone.
  void LeaveEach(std::span<const ProductIndex> products,
                 std::optional<ProductIndex> failed = std::nullopt)
      UMBRA_EXCLUDES(mutex_);
  // Has `device`, the `index`th, render the started `product` into its
  // film, and records the run. The time adds to the device's earlier
  // renders of the product, if it came back to it.
  [[nodiscard]] std::expected<void, Error> RenderProduct(ProductIndex product,
                                                         DeviceIndex index,
                                                         Device& device) const;
  // Whether the frame is halted, or `render`'s counter stopped. No device
  // starts the product then.
  [[nodiscard]] bool IsHalted(const ProductRender& render) const {
    return halted_.load(std::memory_order_acquire) ||
           render.passes->IsStopped();
  }
  // Starts `product`, unless a device has started it already. It returns
  // once the product has started.
  void Start(ProductIndex product) UMBRA_EXCLUDES(mutex_);
  // One device leaves `product`, whose render went as `outcome`. It leaves the
  // later ones too when it failed, the frame is halted, or `every` says so.
  [[nodiscard]] Left LeaveFrom(ProductIndex product, Outcome outcome,
                               Left every = Left::kOneProduct)
      UMBRA_EXCLUDES(mutex_);
  // What a device leaves of `product` on, as LeaveFrom.
  [[nodiscard]] Left WhatLeaves(ProductIndex product, Outcome outcome,
                                Left every) const;
  // Counts one device fewer on `slot`, the slot of `render`, at `now`. The
  // last device to leave ends the product then.
  static void LeaveSlot(Slot& slot, const ProductRender& render,
                        std::chrono::steady_clock::time_point now);
  // Waits until `product` has started, or every device has left it. It
  // returns the product's stage then.
  [[nodiscard]] Stage AwaitStart(ProductIndex product) UMBRA_EXCLUDES(mutex_);
  // Waits until every device has left `product`, and returns its slot then.
  [[nodiscard]] Slot AwaitLeft(ProductIndex product) UMBRA_EXCLUDES(mutex_);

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

template <typename Fail>
void FrameSchedule::RenderOn(DeviceIndex index, Device& device,
                             const Fail& fail) {
  // Read once. The frame may be gone once the device leaves its last product.
  const std::span<const ProductRender> products = products_;
  // The products left with feeds not over, in order. It is off the hot path.
  std::vector<ProductIndex> back;
  for (ProductIndex product; product.Position() < products.size(); ++product) {
    const ProductRender& render = At(products, product);
    if (IsHalted(render)) {
      LeaveEach(back);
      static_cast<void>(LeaveFrom(product, Outcome::kRendered));
      return;
    }
    Start(product);
    auto rendered = RenderProduct(product, index, device);
    if (!rendered.has_value()) {
      fail(std::move(rendered.error()));
      LeaveEach(back);
      static_cast<void>(LeaveFrom(product, Outcome::kFailed));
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
void FrameSchedule::GoBack(DeviceIndex index, Device& device, const Fail& fail,
                           std::vector<ProductIndex>& back) {
  while (!back.empty()) {
    if (halted_.load(std::memory_order_acquire)) {
      LeaveEach(std::exchange(back, {}));
      return;
    }
    const std::vector<ProductIndex> over = TakeOver(back);
    if (back.empty()) {
      // The last leave. The frame may be gone after it.
      LeaveEach(over);
      return;
    }
    LeaveEach(over);
    const ProductIndex product = NextBack(back);
    auto rendered = RenderProduct(product, index, device);
    if (!rendered.has_value()) {
      fail(std::move(rendered.error()));
      LeaveEach(std::exchange(back, {}), product);
      return;
    }
  }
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
  // A counter stopped after every pass was taken leaves the product whole.
  if (slot.stage == Stage::kStarted) {
    slot.end = render.passes->IsStopped() &&
                       render.passes->taken() < render.passes->count()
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

}  // namespace

// The frame added and not finished, if any, and where each device is in the
// frames. Every device's thread and the calling thread share it.
class FramePipeline::Schedule {
 public:
  // The schedule of `devices`, which outlive it. No device is started yet.
  explicit Schedule(
      std::span<Device* const> devices UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : devices_(devices), errors_(devices.size()) {}

  // Renders every frame added on `device`, in order, until the schedule is
  // closed and the device has left every frame added.
  void RenderOn(Device& device) UMBRA_EXCLUDES(mutex_);

  // See FramePipeline::Add.
  void Add(std::span<const ProductRender> products, ProductEvents& events)
      UMBRA_EXCLUDES(mutex_);
  // See FramePipeline::AwaitCommitted.
  void AwaitCommitted() UMBRA_EXCLUDES(mutex_);
  // See FramePipeline::Finish.
  [[nodiscard]] std::expected<void, Error> Finish() UMBRA_EXCLUDES(mutex_);

  // Halts the frame added, if any, and every frame added from now on. Any
  // thread may call it, once or more.
  void Halt() UMBRA_EXCLUDES(mutex_);

  // Halts the render. Each device's thread returns once it has left the
  // frame added.
  void Close() UMBRA_EXCLUDES(mutex_);

 private:
  // Whether more frames may come.
  enum class State : std::uint8_t { kOpen, kClosed };

  // Waits until frame `number` is added, counted from 0 in the order added.
  // It returns null once the schedule is closed without that frame.
  [[nodiscard]] FrameSchedule* UMBRA_NULLABLE AwaitFrame(std::uint64_t number)
      UMBRA_EXCLUDES(mutex_);
  // Has `device`, the `index`th, commit `frame` unless the render is halted.
  // Then it counts the commit.
  void CommitTo(FrameSchedule& frame, DeviceIndex index, Device& device)
      UMBRA_EXCLUDES(mutex_);
  // Has `device`, the `index`th, enter `frame` once its commit is counted.
  // The device renders the products, or leaves them, as its entry says.
  void RenderIn(FrameSchedule& frame, DeviceIndex index, Device& device)
      UMBRA_EXCLUDES(mutex_);
  // Keeps `error` of the `index`th device, unless that device has one
  // already, and halts the render.
  void Fail(DeviceIndex index, Error error) UMBRA_EXCLUDES(mutex_);

  // The devices, in the order the constructor gave.
  std::span<Device* const> devices_;
  // Whether the render is halted.
  std::atomic<bool> halted_{false};
  // Guards everything below.
  std::mutex mutex_;
  // Woken as a frame is added, and as the schedule closes.
  std::condition_variable_any added_;
  // The frame added and not finished. It is null for none.
  std::unique_ptr<FrameSchedule> frame_ UMBRA_GUARDED_BY(mutex_);
  // The frames added so far. It is the number that the next frame takes.
  std::uint64_t added_count_ UMBRA_GUARDED_BY(mutex_) = 0;
  // See State.
  State state_ UMBRA_GUARDED_BY(mutex_) = State::kOpen;
  // Each device's first error, in the devices' order.
  std::vector<std::optional<Error>> errors_ UMBRA_GUARDED_BY(mutex_);
};

void FramePipeline::Schedule::RenderOn(Device& device) {
  const DeviceIndex index = IndexOf(devices_, device);
  for (std::uint64_t number = 0;; ++number) {
    FrameSchedule* const UMBRA_NULLABLE frame = AwaitFrame(number);
    if (frame == nullptr) {
      return;
    }
    CommitTo(*frame, index, device);
    RenderIn(*frame, index, device);
  }
}

void FramePipeline::Schedule::CommitTo(FrameSchedule& frame, DeviceIndex index,
                                       Device& device) {
  // A frame is finished and destroyed only once every device has entered
  // it. Entry follows the count of the commit, so the frame outlives the call.
  if (halted_.load(std::memory_order_acquire)) {
    frame.CountCommitted(index, FrameSchedule::Entry::kLeaves);
    return;
  }
  if (auto committed = frame.events().Commit(device); !committed.has_value()) {
    // A device that ran out of memory sits the frame out, which is no
    // failure. The frames in progress warned once as it ran out.
    if (committed.error().code() == ErrorCode::kResourceExhausted) {
      UMBRA_LOG_DEBUG(kDevice, "{} sits the frame out: {}", device.name(),
                      committed.error().message());
    } else {
      Fail(index, std::move(committed.error()));
    }
    frame.CountCommitted(index, FrameSchedule::Entry::kLeaves);
    return;
  }
  // The count comes before the render, so the host waits on the commit alone.
  frame.CountCommitted(index, frame.HasProducts()
                                  ? FrameSchedule::Entry::kRenders
                                  : FrameSchedule::Entry::kNothing);
}

void FramePipeline::Schedule::RenderIn(FrameSchedule& frame, DeviceIndex index,
                                       Device& device) {
  // Read before the entry. A frame with no product may be gone after it.
  const bool has_products = frame.HasProducts();
  const FrameSchedule::Entry entry = frame.Enter(index);
  if (!has_products) {
    return;
  }
  if (entry == FrameSchedule::Entry::kLeaves) {
    frame.LeaveAll();
    return;
  }
  frame.RenderOn(index, device,
                 [this, index](Error error) { Fail(index, std::move(error)); });
}

FrameSchedule* UMBRA_NULLABLE
FramePipeline::Schedule::AwaitFrame(std::uint64_t number) {
  const std::scoped_lock lock(mutex_);
  // A frame is forgotten only once every device has entered it. The asking
  // device has not entered frame `number`. So once frame `number` is added,
  // it is the frame added.
  while (number >= added_count_ && state_ == State::kOpen) {
    added_.wait(mutex_);
  }
  return number < added_count_ ? frame_.get() : nullptr;
}

void FramePipeline::Schedule::Add(std::span<const ProductRender> products,
                                  ProductEvents& events) {
  {
    const std::scoped_lock lock(mutex_);
    // No device holds two frames. A device that has left the frame added
    // would enter the next one at once.
    if (frame_ != nullptr) {
      base::diagnostic::Log(
          base::diagnostic::LogLevel::kFatal,
          base::diagnostic::LogComponent::kDevice,
          std::format("frame {} added while frame {} is not finished",
                      added_count_, added_count_ - 1));
      std::abort();
    }
    frame_ = std::make_unique<FrameSchedule>(products, events, devices_.size());
    ++added_count_;
    if (halted_.load(std::memory_order_acquire)) {
      frame_->Halt();
    }
  }
  added_.notify_all();
}

void FramePipeline::Schedule::AwaitCommitted() {
  FrameSchedule* UMBRA_NULLABLE frame = nullptr;
  {
    const std::scoped_lock lock(mutex_);
    frame = frame_.get();
  }
  // Only the calling thread, which waits here, forgets a frame.
  if (frame != nullptr) {
    frame->AwaitCommitted();
  }
}

std::expected<void, Error> FramePipeline::Schedule::Finish() {
  FrameSchedule* UMBRA_NULLABLE frame = nullptr;
  {
    const std::scoped_lock lock(mutex_);
    frame = frame_.get();
  }
  if (frame == nullptr) {
    return std::unexpected(
        Error(ErrorCode::kInternal, "no frame is left to finish"));
  }
  frame->FinishInOrder();
  // A device leaves a frame with no product by entering it alone.
  frame->AwaitEntered();
  const std::scoped_lock lock(mutex_);
  frame_.reset();
  for (const auto& [device, error] : std::views::zip(devices_, errors_)) {
    if (error.has_value()) {
      return std::unexpected(Error(
          error->code(),
          std::format("device {}: {}", device->name(), error->message())));
    }
  }
  return {};
}

void FramePipeline::Schedule::Fail(DeviceIndex index, Error error) {
  {
    const std::scoped_lock lock(mutex_);
    std::optional<Error>& kept = errors_.at(index.Position());
    if (!kept.has_value()) {
      kept = std::move(error);
    }
  }
  Halt();
}

void FramePipeline::Schedule::Halt() {
  halted_.store(true, std::memory_order_release);
  // Halt under the lock, so the frame is not forgotten while it halts.
  const std::scoped_lock lock(mutex_);
  if (frame_ != nullptr) {
    frame_->Halt();
  }
}

void FramePipeline::Schedule::Close() {
  Halt();
  {
    const std::scoped_lock lock(mutex_);
    state_ = State::kClosed;
  }
  added_.notify_all();
}

FramePipeline::FramePipeline(std::span<Device* const> devices)
    : schedule_(std::make_unique<Schedule>(devices)),
      rendering_([schedule = schedule_.get(), devices] {
        base::thread::ConfigureThread("frames");
        // The schedule keeps each device's errors, so no device's thread
        // fails. A thread that did fail would halt the render all the same.
        if (const auto ran = OnEachDevice(devices,
                                          [schedule](Device& device) {
                                            schedule->RenderOn(device);
                                            return std::expected<void, Error>();
                                          });
            !ran.has_value()) {
          schedule->Halt();
        }
      }) {}

FramePipeline::~FramePipeline() {
  schedule_->Close();
  rendering_.join();
}

void FramePipeline::Add(std::span<const ProductRender> products,
                        ProductEvents& events) {
  schedule_->Add(products, events);
}

void FramePipeline::AwaitCommitted() { schedule_->AwaitCommitted(); }

std::expected<void, Error> FramePipeline::Finish() {
  return schedule_->Finish();
}

}  // namespace umbra::device::pipeline
