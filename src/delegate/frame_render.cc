// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the devices render the frames, one at a time, each device moving on
// to the next product on its own (see src/delegate/frame_render.h).
//
// 1. One host thread per device (device::OnEachDevice), itself run from a
//    thread of its own that the pipeline starts, so that the calling thread
//    is free to add and finish the frames: each device's thread waits for
//    the next frame added. Unless the render is halted, it commits the
//    frame (ProductEvents::Commit), then counts itself committed, with what
//    it does in the frame: render its products, leave them unstarted, once
//    halted, its commit failed or the device ran out of memory, at this
//    commit or an earlier one (kResourceExhausted: it sits the frame out,
//    halting nothing), or
//    nothing, for a frame with none. It then enters the frame, taking what
//    it does there, and does it, so that no wait for its commit lasts.
// 2. In a frame, before a product, a device looks whether the frame is
//    halted, or the product's counter stopped, and leaves the product
//    unstarted if so. Otherwise the first device to reach the product tells
//    the events it starts, under the product's std::call_once, so every
//    other device waits for that call before rendering it; then it renders,
//    reads the clock, and leaves the product.
// 2a. A product whose render returns with its feed not over
//    (device::PassCounter::IsOver), which on a render node gave nothing
//    for now while another feed held passes, is not left: the device
//    keeps it to go back to, in order. Once through every product, it
//    goes back (GoBack): it leaves those now over, renders the first that
//    holds passes, or else waits in the first, until none is left.
// 3. Leaving a product, under the frame's lock, counts one device fewer on
//    it, and wakes the calling thread, still under the lock, since that
//    thread may destroy the frame as soon as the last device has left; the
//    last to leave reads the clock as the product's end.
// 4. A device that fails keeps its first error, then halts the render: it
//    marks the frame halted, so that no device starts another product, then
//    stops the counter of every product not finished, so that every device
//    finishes the batch it renders; it leaves its product failed, and every
//    later product of the frame unstarted. Every frame added later is
//    halted as it is added.
// 5. The calling thread finishes the frame, its products in order: it
//    waits until the product has started or every device has left it,
//    tells the events it is the oldest if it started, waits until every
//    device has left it, then tells the events it is finished, and how it
//    ended. Once every device has entered the frame, the last touch of a
//    frame with no product, it forgets the frame, which no device reads any
//    more.

#include "frame_render.h"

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

#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/safety.h"
#include "umbra/core/thread_setup.h"
#include "umbra/device/device.h"
#include "umbra/device/device_threads.h"
#include "umbra/device/pass_counter.h"

namespace umbra::delegate::internal {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The element of `items` at `index`, which is within it.
template <typename T>
T& At(std::span<T> items, std::size_t index) {
  return items.subspan(index, 1).front();
}

// The position of `device` among `devices`.
std::size_t IndexOf(std::span<device::Device* const> devices,
                    const device::Device& device) {
  return static_cast<std::size_t>(std::ranges::distance(
      devices.begin(), std::ranges::find(devices, &device)));
}

// Where the devices are in one frame's products, shared by every device's
// thread and the calling thread.
class FrameSchedule {
 public:
  // The schedule of `products` on `devices` devices, which tells `events`;
  // both outlive it.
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
    // Leaves every product unstarted: the render is halted, the commit
    // failed, or the frame does not fit the device.
    kLeaves,
    // Nothing: the frame has no product.
    kNothing,
  };

  // The events the frame tells.
  [[nodiscard]] ProductEvents& events() const { return *events_; }
  // Whether the frame has a product for the devices to render.
  [[nodiscard]] bool HasProducts() const { return !products_.empty(); }

  // Renders the products, in order, on `device`, the `index`th, until the
  // frame is halted; then goes back to each product it left whose feed was
  // not over, to render the passes it is given later, until every one is
  // (device::PassCounter::IsOver). A device that fails has `fail` keep its
  // error and halt the render before it leaves the product it failed: the
  // calling thread may finish the frame, and read the errors kept, as soon
  // as the last device has left.
  template <typename Fail>
  void RenderOn(std::size_t index, device::Device& device, const Fail& fail)
      UMBRA_EXCLUDES(mutex_);

  // One device, which has started no product of the frame, leaves every
  // one: the render is halted, its commit failed, or the frame does not fit
  // it. It asks nothing of the frame: the device may have read that the
  // render is halted before the halt has reached this frame.
  void LeaveAll() UMBRA_EXCLUDES(mutex_);

  // Halts the frame: no device starts another product, and the counter of
  // every product not finished is stopped; a finished product's render,
  // its counter included, may be gone. Callable from any thread, once or
  // more.
  void Halt() UMBRA_EXCLUDES(mutex_);

  // The `index`th device has committed the frame, or never will, and does
  // `entry` in it.
  void CountCommitted(std::size_t index, Entry entry) UMBRA_EXCLUDES(mutex_);

  // Waits until every device has committed the frame, or never will.
  void AwaitCommitted() UMBRA_EXCLUDES(mutex_);

  // Waits until the `index`th device has counted its commit, and gives
  // what it does in the frame; the device's thread that renders takes it,
  // and its call is the last touch of a frame with no product.
  [[nodiscard]] Entry Enter(std::size_t index) UMBRA_EXCLUDES(mutex_);

  // Waits until every device has entered the frame.
  void AwaitEntered() UMBRA_EXCLUDES(mutex_);

  // Takes the products in order on the calling thread: tells the events
  // each is the oldest, once started, then finished, once every device has
  // left it.
  void FinishInOrder() UMBRA_EXCLUDES(mutex_);

 private:
  // Whether a device has started a product, and failed it.
  enum class Stage : std::uint8_t {
    // No device has started it.
    kWaiting,
    // A device has started it.
    kStarted,
    // A device has failed it.
    kFailed,
  };

  // Where a product is, under the lock.
  struct Slot {
    // The devices that have not left it yet.
    std::size_t left = 0;
    // See Stage.
    Stage stage = Stage::kWaiting;
    // How it ended, once the last device left it: stopped only when its
    // counter was stopped then, since a halt stops the counters of products
    // already rendered too, which are whole.
    ProductEnd end = ProductEnd::kNotStarted;
    // When the last device left it.
    std::chrono::steady_clock::time_point returned;
  };

  // How a device's render of a product went.
  enum class Outcome : std::uint8_t { kRendered, kFailed };

  // What a device left.
  enum class Left : std::uint8_t {
    // The product it rendered: it takes the next.
    kOneProduct,
    // The product and every one after it: the frame is halted, or the
    // device renders none of it.
    kEveryProductLeft,
  };

  // Goes back, on `device`, the `index`th, to the products of `back`,
  // which it left with their feeds not over, in their order: renders the
  // first that holds passes, or waits in the first, until each is over,
  // and leaves it then; leaves them all once the frame is halted, or the
  // device fails, as RenderOn says. Leaves `back` empty.
  template <typename Fail>
  void GoBack(std::size_t index, device::Device& device, const Fail& fail,
              std::vector<std::size_t>& back) UMBRA_EXCLUDES(mutex_);
  // Takes the products of `back` whose feeds are over out of it, and gives
  // them, in their order.
  [[nodiscard]] std::vector<std::size_t> TakeOver(
      std::vector<std::size_t>& back) const;
  // The product of `back`, not empty, a device goes back to: the first
  // whose feed holds passes, else the first, to wait in.
  [[nodiscard]] std::size_t NextBack(std::span<const std::size_t> back) const;
  // One device leaves each product of `products`, alone, the `failed`th of
  // the frame, if any, failed. With none, it touches nothing of the frame,
  // which may be gone.
  void LeaveEach(std::span<const std::size_t> products,
                 std::optional<std::size_t> failed = std::nullopt)
      UMBRA_EXCLUDES(mutex_);
  // Has `device`, the `index`th, render the `product`th product, started,
  // into its film, and records its run: its time adds to that of its
  // renders of the product before, if it came back to it.
  [[nodiscard]] std::expected<void, Error> RenderProduct(
      std::size_t product, std::size_t index, device::Device& device) const;
  // Whether the frame is halted, or `render`'s counter stopped: no device
  // starts it then.
  [[nodiscard]] bool IsHalted(const ProductRender& render) const {
    return halted_.load(std::memory_order_acquire) ||
           render.passes->IsStopped();
  }
  // Starts the `index`th product, unless a device has started it already;
  // returns once it has started.
  void Start(std::size_t index) UMBRA_EXCLUDES(mutex_);
  // One device leaves the `index`th product, its render having gone as
  // `outcome`, and every product after it when it failed, the frame is
  // halted or `every` says so.
  [[nodiscard]] Left LeaveFrom(std::size_t index, Outcome outcome,
                               Left every = Left::kOneProduct)
      UMBRA_EXCLUDES(mutex_);
  // What a device leaves of the `index`th product on, as LeaveFrom.
  [[nodiscard]] Left WhatLeaves(std::size_t index, Outcome outcome,
                                Left every) const;
  // One device fewer on `slot`, that of `render`, at `now`: the last to
  // leave ends it then.
  static void LeaveSlot(Slot& slot, const ProductRender& render,
                        std::chrono::steady_clock::time_point now);
  // Waits until the `index`th product has started, or every device has left
  // it; gives its stage then.
  [[nodiscard]] Stage AwaitStart(std::size_t index) UMBRA_EXCLUDES(mutex_);
  // Waits until every device has left the `index`th product, and gives its
  // slot then.
  [[nodiscard]] Slot AwaitLeft(std::size_t index) UMBRA_EXCLUDES(mutex_);

  // What the constructor gave.
  std::span<const ProductRender> products_;
  ProductEvents* events_;
  std::size_t devices_;
  // Each product's start, once.
  std::vector<std::once_flag> starts_;
  // Whether the frame is halted: set before the counters are stopped, so a
  // device that sees a counter not stopped yet still sees the halt.
  std::atomic<bool> halted_{false};
  // Guards the slots and the devices committed.
  std::mutex mutex_;
  // Woken whenever a slot or the devices committed change.
  std::condition_variable_any changed_;
  // One per product, in their order.
  std::vector<Slot> slots_ UMBRA_GUARDED_BY(mutex_);
  // The devices that have committed the frame, or never will.
  std::size_t committed_ UMBRA_GUARDED_BY(mutex_) = 0;
  // What each device does in the frame, in their order, once it has
  // counted its commit.
  std::vector<std::optional<Entry>> entries_ UMBRA_GUARDED_BY(mutex_);
  // The devices that have entered the frame.
  std::size_t entered_ UMBRA_GUARDED_BY(mutex_) = 0;
};

std::expected<void, Error> FrameSchedule::RenderProduct(
    std::size_t product, std::size_t index, device::Device& device) const {
  const ProductRender& render = At(products_, product);
  DeviceRun& run = At(render.runs, index);
  const auto start = std::chrono::steady_clock::now();
  auto rendered = device.Render(*render.frame, *render.passes,
                                At(render.films, index), run.batches);
  run.time += std::chrono::steady_clock::now() - start;
  return rendered;
}

template <typename Fail>
void FrameSchedule::RenderOn(std::size_t index, device::Device& device,
                             const Fail& fail) {
  // Read once: the frame may be gone as soon as the device has left its
  // last product.
  const std::span<const ProductRender> products = products_;
  // The products it left with their feeds not over, in their order, to go
  // back to. Off the hot path: once per product.
  std::vector<std::size_t> back;
  for (std::size_t product = 0; product < products.size(); ++product) {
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
void FrameSchedule::GoBack(std::size_t index, device::Device& device,
                           const Fail& fail, std::vector<std::size_t>& back) {
  while (!back.empty()) {
    if (halted_.load(std::memory_order_acquire)) {
      LeaveEach(std::exchange(back, {}));
      return;
    }
    const std::vector<std::size_t> over = TakeOver(back);
    if (back.empty()) {
      // The last leave: the frame may be gone after it.
      LeaveEach(over);
      return;
    }
    LeaveEach(over);
    const std::size_t product = NextBack(back);
    auto rendered = RenderProduct(product, index, device);
    if (!rendered.has_value()) {
      fail(std::move(rendered.error()));
      LeaveEach(std::exchange(back, {}), product);
      return;
    }
  }
}

std::vector<std::size_t> FrameSchedule::TakeOver(
    std::vector<std::size_t>& back) const {
  std::vector<std::size_t> over;
  std::erase_if(back, [&](std::size_t product) {
    const bool is_over = At(products_, product).passes->IsOver();
    if (is_over) {
      over.push_back(product);
    }
    return is_over;
  });
  return over;
}

std::size_t FrameSchedule::NextBack(std::span<const std::size_t> back) const {
  const auto held = std::ranges::find_if(back, [&](std::size_t product) {
    return At(products_, product).passes->HasAtHand();
  });
  return held != back.end() ? *held : back.front();
}

void FrameSchedule::LeaveEach(std::span<const std::size_t> products,
                              std::optional<std::size_t> failed) {
  if (products.empty()) {
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  const std::scoped_lock lock(mutex_);
  if (failed.has_value()) {
    slots_.at(*failed).stage = Stage::kFailed;
  }
  for (const std::size_t product : products) {
    LeaveSlot(slots_.at(product), At(products_, product), now);
  }
  // Under the lock: once the last device has left, the calling thread may
  // destroy the frame, its condition variable with it.
  changed_.notify_all();
}

void FrameSchedule::LeaveAll() {
  if (!products_.empty()) {
    static_cast<void>(
        LeaveFrom(0, Outcome::kRendered, Left::kEveryProductLeft));
  }
}

void FrameSchedule::Start(std::size_t index) {
  std::call_once(At(std::span(starts_), index), [this, index] {
    events_->Started(index);
    const std::scoped_lock lock(mutex_);
    slots_.at(index).stage = Stage::kStarted;
    changed_.notify_all();
  });
}

FrameSchedule::Left FrameSchedule::WhatLeaves(std::size_t index,
                                              Outcome outcome,
                                              Left every) const {
  // A device that renders the product leaves it alone; one that stops, or
  // renders none of the frame, leaves it and every product after it.
  return every == Left::kEveryProductLeft || outcome == Outcome::kFailed ||
                 halted_.load(std::memory_order_acquire) ||
                 At(products_, index).passes->IsStopped()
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
  // A counter stopped once every pass was taken leaves the product whole.
  if (slot.stage == Stage::kStarted) {
    slot.end = render.passes->IsStopped() &&
                       render.passes->taken() < render.passes->count()
                   ? ProductEnd::kStopped
                   : ProductEnd::kRendered;
  } else if (slot.stage == Stage::kFailed) {
    slot.end = ProductEnd::kFailed;
  }
}

FrameSchedule::Left FrameSchedule::LeaveFrom(std::size_t index, Outcome outcome,
                                             Left every) {
  const Left left = WhatLeaves(index, outcome, every);
  const auto now = std::chrono::steady_clock::now();
  const std::scoped_lock lock(mutex_);
  if (outcome == Outcome::kFailed) {
    slots_.at(index).stage = Stage::kFailed;
  }
  const std::size_t end =
      left == Left::kEveryProductLeft ? slots_.size() : index + 1;
  for (std::size_t product = index; product < end; ++product) {
    LeaveSlot(slots_.at(product), At(products_, product), now);
  }
  // Under the lock: once the last device has left, the calling thread may
  // destroy the frame, its condition variable with it.
  changed_.notify_all();
  return left;
}

void FrameSchedule::Halt() {
  halted_.store(true, std::memory_order_release);
  // Under the lock, so that no product is finished, and its counter
  // destroyed, while it is stopped: a product is finished only once every
  // device has left it.
  const std::scoped_lock lock(mutex_);
  for (const auto& [slot, render] : std::views::zip(slots_, products_)) {
    if (slot.left > 0) {
      render.passes->Stop();
    }
  }
}

void FrameSchedule::CountCommitted(std::size_t index, Entry entry) {
  const std::scoped_lock lock(mutex_);
  entries_.at(index) = entry;
  ++committed_;
  changed_.notify_all();
}

FrameSchedule::Entry FrameSchedule::Enter(std::size_t index) {
  const std::scoped_lock lock(mutex_);
  std::optional<Entry> entry = entries_.at(index);
  while (!entry.has_value()) {
    changed_.wait(mutex_);
    entry = entries_.at(index);
  }
  ++entered_;
  // Under the lock: once every device has entered a frame with no product,
  // the calling thread may destroy it.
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

FrameSchedule::Stage FrameSchedule::AwaitStart(std::size_t index) {
  const std::scoped_lock lock(mutex_);
  while (slots_.at(index).stage == Stage::kWaiting &&
         slots_.at(index).left > 0) {
    changed_.wait(mutex_);
  }
  return slots_.at(index).stage;
}

FrameSchedule::Slot FrameSchedule::AwaitLeft(std::size_t index) {
  const std::scoped_lock lock(mutex_);
  while (slots_.at(index).left > 0) {
    changed_.wait(mutex_);
  }
  return slots_.at(index);
}

void FrameSchedule::FinishInOrder() {
  for (std::size_t index = 0; index < products_.size(); ++index) {
    if (AwaitStart(index) != Stage::kWaiting) {
      events_->Oldest(index);
    }
    const Slot slot = AwaitLeft(index);
    events_->Finished(index, slot.end, slot.returned);
  }
}

}  // namespace

// The frame added and not finished, if any, and where each device is in
// the frames, shared by every device's thread and the calling thread.
class FramePipeline::Schedule {
 public:
  // The schedule of `devices`, which outlive it; none is started yet.
  explicit Schedule(
      std::span<device::Device* const> devices UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : devices_(devices), errors_(devices.size()) {}

  // Renders every frame added on `device`, in order, until the schedule is
  // closed and the device has left every frame added.
  void RenderOn(device::Device& device) UMBRA_EXCLUDES(mutex_);

  // See FramePipeline::Add.
  void Add(std::span<const ProductRender> products, ProductEvents& events)
      UMBRA_EXCLUDES(mutex_);
  // See FramePipeline::AwaitCommitted.
  void AwaitCommitted() UMBRA_EXCLUDES(mutex_);
  // See FramePipeline::Finish.
  [[nodiscard]] std::expected<void, Error> Finish() UMBRA_EXCLUDES(mutex_);

  // Halts the frame added, if any, and every frame added from now on.
  // Callable from any thread, once or more.
  void Halt() UMBRA_EXCLUDES(mutex_);

  // Halts the render, and has each device's thread return once it has left
  // the frame added.
  void Close() UMBRA_EXCLUDES(mutex_);

 private:
  // Whether more frames may come.
  enum class State : std::uint8_t { kOpen, kClosed };

  // Waits until the frame of number `number`, counted from 0 in the order
  // added, is added; null once the schedule is closed without it.
  [[nodiscard]] FrameSchedule* UMBRA_NULLABLE AwaitFrame(std::uint64_t number)
      UMBRA_EXCLUDES(mutex_);
  // Has `device`, the `index`th, commit `frame`, unless the render is
  // halted, and count its commit.
  void CommitTo(FrameSchedule& frame, std::size_t index, device::Device& device)
      UMBRA_EXCLUDES(mutex_);
  // Has `device`, the `index`th, enter `frame` once its commit is counted,
  // and render its products, or leave them as its commit says.
  void RenderIn(FrameSchedule& frame, std::size_t index, device::Device& device)
      UMBRA_EXCLUDES(mutex_);
  // Keeps `error`, the `index`th device's, unless it has one already, and
  // halts the render.
  void Fail(std::size_t index, Error error) UMBRA_EXCLUDES(mutex_);

  // The devices, in their order.
  std::span<device::Device* const> devices_;
  // Whether the render is halted.
  std::atomic<bool> halted_{false};
  // Guards everything below.
  std::mutex mutex_;
  // Woken as a frame is added, and as the schedule closes.
  std::condition_variable_any added_;
  // The frame added and not finished; null for none.
  std::unique_ptr<FrameSchedule> frame_ UMBRA_GUARDED_BY(mutex_);
  // The frames added, that added last included: the number the next frame
  // added takes.
  std::uint64_t added_count_ UMBRA_GUARDED_BY(mutex_) = 0;
  // See State.
  State state_ UMBRA_GUARDED_BY(mutex_) = State::kOpen;
  // Each device's first error, in their order.
  std::vector<std::optional<Error>> errors_ UMBRA_GUARDED_BY(mutex_);
};

void FramePipeline::Schedule::RenderOn(device::Device& device) {
  const std::size_t index = IndexOf(devices_, device);
  for (std::uint64_t number = 0;; ++number) {
    FrameSchedule* const UMBRA_NULLABLE frame = AwaitFrame(number);
    if (frame == nullptr) {
      return;
    }
    CommitTo(*frame, index, device);
    RenderIn(*frame, index, device);
  }
}

void FramePipeline::Schedule::CommitTo(FrameSchedule& frame, std::size_t index,
                                       device::Device& device) {
  // A frame is finished, and destroyed, only once every device has entered
  // it, which follows the count of its commit: the frame outlives the call.
  if (halted_.load(std::memory_order_acquire)) {
    frame.CountCommitted(index, FrameSchedule::Entry::kLeaves);
    return;
  }
  if (auto committed = frame.events().Commit(device); !committed.has_value()) {
    // A device that ran out of memory sits the frame out, which is no
    // failure; the frames in progress warned once as it ran out.
    if (committed.error().code() == ErrorCode::kResourceExhausted) {
      UMBRA_LOG_DEBUG(kDevice, "{} sits the frame out: {}", device.name(),
                      committed.error().message());
    } else {
      Fail(index, std::move(committed.error()));
    }
    frame.CountCommitted(index, FrameSchedule::Entry::kLeaves);
    return;
  }
  // Counted before the render, so that the host waits on the commit alone.
  frame.CountCommitted(index, frame.HasProducts()
                                  ? FrameSchedule::Entry::kRenders
                                  : FrameSchedule::Entry::kNothing);
}

void FramePipeline::Schedule::RenderIn(FrameSchedule& frame, std::size_t index,
                                       device::Device& device) {
  // Read before the entry: a frame with no product may be gone after it.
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
  // A frame is forgotten only once every device has entered it, so the
  // frame `number`, which the device that asks has not entered, is the
  // frame added once it is added.
  while (number >= added_count_ && state_ == State::kOpen) {
    added_.wait(mutex_);
  }
  return number < added_count_ ? frame_.get() : nullptr;
}

void FramePipeline::Schedule::Add(std::span<const ProductRender> products,
                                  ProductEvents& events) {
  {
    const std::scoped_lock lock(mutex_);
    // No device holds two frames: a device that has left the frame added
    // would enter the next one at once.
    if (frame_ != nullptr) {
      core::Log(core::LogLevel::kFatal, core::LogComponent::kDevice,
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
  // A frame with no product is left by entering it alone.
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

void FramePipeline::Schedule::Fail(std::size_t index, Error error) {
  {
    const std::scoped_lock lock(mutex_);
    std::optional<Error>& kept = errors_.at(index);
    if (!kept.has_value()) {
      kept = std::move(error);
    }
  }
  Halt();
}

void FramePipeline::Schedule::Halt() {
  halted_.store(true, std::memory_order_release);
  // Under the lock, so that the frame is not forgotten while it is halted.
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

FramePipeline::FramePipeline(std::span<device::Device* const> devices)
    : schedule_(std::make_unique<Schedule>(devices)),
      rendering_([schedule = schedule_.get(), devices] {
        core::ConfigureThread("frames");
        // Each device's errors are the schedule's to keep, so no device's
        // thread fails; one that did would halt the render all the same.
        if (const auto ran =
                device::OnEachDevice(devices,
                                     [schedule](device::Device& device) {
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

}  // namespace umbra::delegate::internal
