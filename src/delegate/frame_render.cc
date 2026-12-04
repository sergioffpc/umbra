// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the devices render the frames, each moving on to the next product,
// and to the next frame, on its own (see src/delegate/frame_render.h).
//
// 1. One host thread per device (device::OnEachDevice), itself run from a
//    thread of its own that the pipeline starts, so that the calling thread
//    is free to add and finish the frames: each device's thread goes
//    through the frames in the order they are added, waiting for the next
//    one when it has left every frame added. Unless the render is halted,
//    it commits the frame (ProductEvents::Commit), then counts itself
//    committed, with what it does in the frame: render its products, leave
//    them unstarted, once halted, its commit failed or the frame does not
//    fit it (kResourceExhausted: it sits the frame out, halting nothing),
//    or nothing, for a frame with none. It then enters the frame, taking what
//    it does there, and does it, so that no wait for its commit lasts. One that
//    leaves the products unstarted leaves them all without looking at the
//    frame: it may have read that the render is halted before the halt, which
//    marks the frames one by one, has reached this one.
// 1a. With remote workers, a device that renders one product at a time
//    waits for the next frame on their bell
//    (device::RemoteWorkers::return_bell), which they ring as passes come
//    back, and the pipeline as a frame is added, a device leaves a frame
//    and the schedule closes: it comes back for returned passes before the
//    first wait and after each ring.
// 2. In a frame, before a product, a device looks whether the frame is
//    halted, or the product's counter stopped, and leaves the product
//    unstarted if so. Otherwise the first device to reach the product tells
//    the events it starts, under the product's std::call_once, so every
//    other device waits for that call before rendering it; then it marks
//    its watch begun, renders, reads the clock and its workers' figures,
//    marks its watch done, and leaves the product.
// 2a. The device of the workers of a distributed render
//    (device::RemoteWorkers), which renders several products at once,
//    commits each frame on a thread of its own instead, as soon as the frame
//    is added, and its own thread enters each frame once it is committed.
//    It does the same for each product but renders it on a lane, a host
//    thread of its own, which leaves that product alone once its render
//    returns. Before each product, its own thread waits until the device
//    has room for it (device::RemoteWorkers::AwaitRoomFor), given the frame's
//    number, then looks again whether the frame is halted; it starts the
//    product, and goes on to the next, and to the next frame, while the
//    lanes render. Its lanes are joined once done, and all of them as its
//    thread returns, after its commit thread. The lane's leave is its last
//    touch of the frame, as a device's is.
// 3. Leaving a product, under the frame's lock, counts one device fewer on
//    it, and wakes the calling thread, still under the lock, since that
//    thread may destroy the frame as soon as the last device has left; the
//    last to leave reads the clock as the product's end.
// 4. A device that fails keeps its first error, then halts the render: it
//    marks every frame halted, so that no device starts another product,
//    then stops the counter of every product not finished, so that every
//    device finishes the batch it renders, then halts the device of remote
//    workers, if any (device::RemoteWorkers::Halt); it leaves its product
//    failed, and every later product of the frame unstarted.
// 5. With a run control, a host thread of its own polls it every few tens
//    of milliseconds, and halts the render as a failure does once the run
//    is asked to stop.
// 6. The calling thread finishes the oldest frame, its products in order:
//    it waits until the product has started or every device has left it,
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
#include <deque>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

#include "frame_progress.h"
#include "umbra/core/bell.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/safety.h"
#include "umbra/core/thread_setup.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/device.h"
#include "umbra/device/device_threads.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/remote_workers.h"

namespace umbra::delegate::internal {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// How often the watch of a run control looks whether the run is asked to
// stop: often enough that a signal stops the devices within a batch or so,
// rarely enough to cost nothing.
constexpr std::chrono::milliseconds kStopPoll{20};

// The product a device about to start it stands before, when it has left
// every product of its frame.
constexpr std::size_t kAllProducts = std::numeric_limits<std::size_t>::max();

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

// The host threads that render the products of a device that renders
// several at once, one per product, from its start to the device's leave of
// it; owned by the thread that drives the device.
class Lanes {
 public:
  Lanes() = default;
  Lanes(const Lanes&) = delete;
  Lanes& operator=(const Lanes&) = delete;
  Lanes(Lanes&&) = delete;
  Lanes& operator=(Lanes&&) = delete;
  // Joins every lane.
  ~Lanes() = default;

  // Runs `render` on a lane of its own, once the lanes done are joined.
  void Run(std::function<void()> render) {
    std::erase_if(lanes_, [](Lane& lane) {
      if (!lane.done.load(std::memory_order_acquire)) {
        return false;
      }
      lane.thread.join();
      return true;
    });
    Lane& lane = lanes_.emplace_back();
    lane.thread = std::jthread([&lane, render = std::move(render)] {
      core::ConfigureThread("frame-lane");
      render();
      lane.done.store(true, std::memory_order_release);
    });
  }

 private:
  // One lane: its thread, and whether it is done, which the thread sets
  // last.
  struct Lane {
    // See Lane.
    std::atomic<bool> done{false};
    std::jthread thread;
  };

  // The lanes not yet joined; a list, so that a lane stays put while its
  // thread runs.
  std::list<Lane> lanes_;
};

// Where the devices are in one frame's products, shared by every device's
// thread and the calling thread.
class FrameSchedule {
 public:
  // The schedule of `products`, of frame `number`, counted from 0 in the
  // order added, on `devices` devices, which tells `events`; both outlive
  // it.
  FrameSchedule(std::span<const ProductRender> products
                    UMBRA_LIFETIME_CAPTURE_BY_THIS,
                ProductEvents& events UMBRA_LIFETIME_CAPTURE_BY_THIS,
                std::uint32_t number, std::size_t devices)
      : products_(products),
        events_(&events),
        number_(number),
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
    // Leaves every product unstarted: the render is halted, or the commit
    // failed.
    kLeaves,
    // Nothing: the frame has no product.
    kNothing,
  };

  // The events the frame tells.
  [[nodiscard]] ProductEvents& events() const { return *events_; }
  // Whether the frame has a product for the devices to render.
  [[nodiscard]] bool HasProducts() const { return !products_.empty(); }

  // Renders the products, in order, on `device`, the `index`th, until the
  // frame is halted. A device that fails has `fail` keep its error and halt
  // the render before it leaves the product it failed: the calling thread
  // may finish the frame, and read the errors kept, as soon as the last
  // device has left. A device that renders several products at once
  // renders each on one of `lanes`. A device that renders one product at a
  // time calls `between`, given the product it is about to start, before
  // each.
  void RenderOn(std::size_t index, device::Device& device, Lanes& lanes,
                const std::function<void(Error)>& fail,
                const std::function<void(std::size_t)>& between)
      UMBRA_EXCLUDES(mutex_);

  // The products of the frame.
  [[nodiscard]] std::size_t products() const { return products_.size(); }
  // The counter of the `index`th product.
  [[nodiscard]] const device::PassCounter& PassesOf(std::size_t index) const {
    return *At(products_, index).passes;
  }

  // A device comes back to the first product before the `end`th that it
  // has left with passes returned that no worker of `remote` renders, and
  // that another device has not left yet, so that it is not finished: its
  // index, or none.
  [[nodiscard]] std::optional<std::size_t> ReenterReturned(
      std::size_t end, device::RemoteWorkers& remote) UMBRA_EXCLUDES(mutex_);

  // Has `device`, the `index`th, come back to the `product`th product,
  // which it has reentered, render the passes it takes into a film of its
  // own, combine that film with the one it handed the product before, and
  // leave the product again. A device that fails has `fail` keep its error
  // and halt the render before it leaves the product failed, as RenderOn.
  void Revisit(std::size_t product, std::size_t index, device::Device& device,
               const std::function<void(Error)>& fail) UMBRA_EXCLUDES(mutex_);

  // A device that has reentered the `index`th product leaves it again,
  // failed, before it rendered anything of it.
  void LeaveFailed(std::size_t index) UMBRA_EXCLUDES(mutex_);

  // One device, which has started no product of the frame, leaves every
  // one: the render is halted, or its commit failed. It asks nothing of the
  // frame: the device may have read that the render is halted before the
  // halt has reached this frame.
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

  // Which products a device leaves.
  enum class Reach : std::uint8_t {
    // The product, and every one after it when it failed or the frame is
    // halted.
    kAsTheFrameGoes,
    // The product alone: a lane's, whose device's thread leaves the later
    // ones itself.
    kThisProduct,
    // The product and every one after it, whatever the frame says: those of
    // a device that renders none of the frame.
    kToTheLastProduct,
  };

  // What a device left.
  enum class Left : std::uint8_t {
    // The product it rendered: it takes the next.
    kOneProduct,
    // The product and every one after it: the frame is halted, or the
    // device renders none of it.
    kEveryProductLeft,
  };

  // RenderOn for a device that renders one product at a time, on its own
  // thread, calling `between` before each product.
  void RenderInOrder(std::size_t index, device::Device& device,
                     const std::function<void(Error)>& fail,
                     const std::function<void(std::size_t)>& between)
      UMBRA_EXCLUDES(mutex_);
  // RenderOn for the device of remote workers, `remote`, which renders
  // several at once, on `lanes`.
  void RenderOnLanes(std::size_t index, device::Device& device,
                     device::RemoteWorkers& remote, Lanes& lanes,
                     const std::function<void(Error)>& fail)
      UMBRA_EXCLUDES(mutex_);
  // Renders the `product`th product, started, on `device`, the `index`th,
  // on the lane this runs on; has `fail` keep its error, and leaves the
  // product alone.
  void RenderOnLane(std::size_t product, std::size_t index,
                    device::Device& device,
                    const std::function<void(Error)>& fail)
      UMBRA_EXCLUDES(mutex_);
  // Has `device`, the `index`th, render the `product`th product, started,
  // into its film, its watch begun, and records its run; marks its watch
  // done.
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
  // `outcome`, and the products after it that `reach` says.
  [[nodiscard]] Left LeaveFrom(std::size_t index, Outcome outcome,
                               Reach reach = Reach::kAsTheFrameGoes)
      UMBRA_EXCLUDES(mutex_);
  // What a device leaves of the `index`th product on, as LeaveFrom.
  [[nodiscard]] Left WhatLeaves(std::size_t index, Outcome outcome,
                                Reach reach) const;
  // Waits until the `index`th product has started, or every device has left
  // it; gives its stage then.
  [[nodiscard]] Stage AwaitStart(std::size_t index) UMBRA_EXCLUDES(mutex_);
  // Waits until every device has left the `index`th product, and gives its
  // slot then.
  [[nodiscard]] Slot AwaitLeft(std::size_t index) UMBRA_EXCLUDES(mutex_);

  // What the constructor gave.
  std::span<const ProductRender> products_;
  ProductEvents* events_;
  std::uint32_t number_;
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

void FrameSchedule::RenderOn(std::size_t index, device::Device& device,
                             Lanes& lanes,
                             const std::function<void(Error)>& fail,
                             const std::function<void(std::size_t)>& between) {
  if (device::RemoteWorkers* const UMBRA_NULLABLE remote =
          device.remote_workers();
      remote != nullptr) {
    RenderOnLanes(index, device, *remote, lanes, fail);
    return;
  }
  RenderInOrder(index, device, fail, between);
}

std::expected<void, Error> FrameSchedule::RenderProduct(
    std::size_t product, std::size_t index, device::Device& device) const {
  const ProductRender& render = At(products_, product);
  DeviceRun& run = At(render.runs, index);
  const auto start = std::chrono::steady_clock::now();
  auto rendered = device.Render(*render.frame, *render.passes,
                                At(render.films, index), run.batches);
  run.time = std::chrono::steady_clock::now() - start;
  if (device::RemoteWorkers* const UMBRA_NULLABLE remote =
          device.remote_workers();
      remote != nullptr) {
    run.workers = remote->TakeRenderWorkers(*render.passes);
  }
  At(render.watches, index).done.store(true, std::memory_order_release);
  // A checkpoint that waits for the device's copy waits no more.
  if (render.frame->copies != nullptr) {
    render.frame->copies->Answered();
  }
  return rendered;
}

void FrameSchedule::RenderOnLanes(std::size_t index, device::Device& device,
                                  device::RemoteWorkers& remote, Lanes& lanes,
                                  const std::function<void(Error)>& fail) {
  // Read once: the frame may be gone as soon as the last lane has left its
  // product.
  const std::span<const ProductRender> products = products_;
  const std::uint32_t number = number_;
  for (std::size_t product = 0; product < products.size(); ++product) {
    const ProductRender& render = At(products, product);
    if (!IsHalted(render)) {
      remote.AwaitRoomFor(*render.passes, number);
    }
    if (IsHalted(render)) {
      static_cast<void>(LeaveFrom(product, Outcome::kRendered));
      return;
    }
    Start(product);
    At(render.watches, index).begun.store(true, std::memory_order_release);
    lanes.Run([this, product, index, &device, fail] {
      RenderOnLane(product, index, device, fail);
    });
  }
}

void FrameSchedule::RenderOnLane(std::size_t product, std::size_t index,
                                 device::Device& device,
                                 const std::function<void(Error)>& fail) {
  auto rendered = RenderProduct(product, index, device);
  if (!rendered.has_value()) {
    fail(std::move(rendered.error()));
  }
  static_cast<void>(LeaveFrom(
      product, rendered.has_value() ? Outcome::kRendered : Outcome::kFailed,
      Reach::kThisProduct));
}

void FrameSchedule::RenderInOrder(
    std::size_t index, device::Device& device,
    const std::function<void(Error)>& fail,
    const std::function<void(std::size_t)>& between) {
  // Read once: the frame may be gone as soon as the device has left its
  // last product.
  const std::span<const ProductRender> products = products_;
  for (std::size_t product = 0; product < products.size(); ++product) {
    between(product);
    const ProductRender& render = At(products, product);
    if (IsHalted(render)) {
      static_cast<void>(LeaveFrom(product, Outcome::kRendered));
      return;
    }
    Start(product);
    At(render.watches, index).begun.store(true, std::memory_order_release);
    auto rendered = RenderProduct(product, index, device);
    if (!rendered.has_value()) {
      fail(std::move(rendered.error()));
      static_cast<void>(LeaveFrom(product, Outcome::kFailed));
      return;
    }
    if (LeaveFrom(product, Outcome::kRendered) == Left::kEveryProductLeft) {
      return;
    }
  }
}

std::optional<std::size_t> FrameSchedule::ReenterReturned(
    std::size_t end, device::RemoteWorkers& remote) {
  for (std::size_t product = 0; product < std::min(end, products_.size());
       ++product) {
    // Under the frame's lock, and only of a product another device has not
    // left: once every device has left it, it is finished, and its counter
    // may be gone. The workers' device takes its own lock after this one,
    // as it does when Halt stops a counter.
    const std::scoped_lock lock(mutex_);
    Slot& slot = slots_.at(product);
    if (slot.left > 0 && slot.stage == Stage::kStarted &&
        remote.HasReturnedPasses(*At(products_, product).passes)) {
      ++slot.left;
      return product;
    }
  }
  return std::nullopt;
}

void FrameSchedule::Revisit(std::size_t product, std::size_t index,
                            device::Device& device,
                            const std::function<void(Error)>& fail) {
  const ProductRender& render = At(products_, product);
  // A film of its own: the device's film of the product holds its first
  // render, which a render into it would replace. The batches are not
  // recorded: the product's figures keep those of its first render.
  device::HostFilm again;
  device::BatchLog batches;
  const auto start = std::chrono::steady_clock::now();
  auto rendered = device.Render(*render.frame, *render.passes, again, batches);
  At(render.runs, index).time += std::chrono::steady_clock::now() - start;
  if (rendered.has_value()) {
    rendered = device::AddFilm(At(render.films, index), again);
  }
  if (!rendered.has_value()) {
    fail(std::move(rendered.error()));
    static_cast<void>(
        LeaveFrom(product, Outcome::kFailed, Reach::kThisProduct));
    return;
  }
  static_cast<void>(
      LeaveFrom(product, Outcome::kRendered, Reach::kThisProduct));
}

void FrameSchedule::LeaveFailed(std::size_t index) {
  static_cast<void>(LeaveFrom(index, Outcome::kFailed, Reach::kThisProduct));
}

void FrameSchedule::LeaveAll() {
  if (!products_.empty()) {
    static_cast<void>(
        LeaveFrom(0, Outcome::kRendered, Reach::kToTheLastProduct));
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
                                              Reach reach) const {
  // A device that renders the product leaves it alone; one that stops
  // leaves it and every product after it, but on a lane; one that renders
  // none of the frame leaves them all.
  if (reach == Reach::kToTheLastProduct) {
    return Left::kEveryProductLeft;
  }
  return reach == Reach::kAsTheFrameGoes &&
                 (outcome == Outcome::kFailed ||
                  halted_.load(std::memory_order_acquire) ||
                  At(products_, index).passes->IsStopped())
             ? Left::kEveryProductLeft
             : Left::kOneProduct;
}

FrameSchedule::Left FrameSchedule::LeaveFrom(std::size_t index, Outcome outcome,
                                             Reach reach) {
  const Left left = WhatLeaves(index, outcome, reach);
  const auto now = std::chrono::steady_clock::now();
  // One device fewer on `slot`, that of `render`; the last to leave ends
  // it now.
  const auto leave = [now](Slot& slot, const ProductRender& render) {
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
  };
  const std::scoped_lock lock(mutex_);
  if (outcome == Outcome::kFailed) {
    slots_.at(index).stage = Stage::kFailed;
  }
  const std::size_t end =
      left == Left::kEveryProductLeft ? slots_.size() : index + 1;
  for (std::size_t product = index; product < end; ++product) {
    leave(slots_.at(product), At(products_, product));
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

// The frames added and not finished, and where each device is in them,
// shared by every device's thread, the run control's watch and the calling
// thread.
class FramePipeline::Schedule {
 public:
  // The schedule of `devices`, which outlive it; none is started yet.
  explicit Schedule(
      std::span<device::Device* const> devices UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : devices_(devices),
        remote_(RemoteOf(devices)),
        left_(devices.size(), 0),
        errors_(devices.size()) {}

  // Renders every frame added on `device`, in order, until the schedule is
  // closed and the device has left every frame added.
  void RenderOn(device::Device& device) UMBRA_EXCLUDES(mutex_);

  // See FramePipeline::Add.
  void Add(std::span<const ProductRender> products, ProductEvents& events)
      UMBRA_EXCLUDES(mutex_);
  // See FramePipeline::AwaitCommitted.
  void AwaitCommitted() UMBRA_EXCLUDES(mutex_);
  // See FramePipeline::FinishOldest.
  [[nodiscard]] std::expected<void, Error> FinishOldest()
      UMBRA_EXCLUDES(mutex_);

  // Halts every frame added, and every frame added from now on, and the
  // device of remote workers, if any. Callable from any thread, once or
  // more.
  void Halt() UMBRA_EXCLUDES(mutex_);

  // Halts the render, and has each device's thread return once it has left
  // every frame added.
  void Close() UMBRA_EXCLUDES(mutex_);

 private:
  // Whether more frames may come.
  enum class State : std::uint8_t { kOpen, kClosed };

  // A frame of the schedule a device comes back to, and its product.
  struct Revisit {
    // The frame, which the device has reentered; null for none.
    FrameSchedule* UMBRA_NULLABLE frame = nullptr;
    // Its number, counted from 0 in the order added.
    std::uint64_t number = 0;
    // The product's index in it.
    std::size_t product = 0;
  };

  // The remote workers among `devices`, if any.
  static device::RemoteWorkers* UMBRA_NULLABLE
  RemoteOf(std::span<device::Device* const> devices);

  // Waits until the frame of number `number`, counted from 0 in the order
  // added, is added; null once the schedule is closed without it. While it
  // waits, with remote workers, it calls `idle`, when set, first and then
  // whenever their bell rings (device::RemoteWorkers::return_bell).
  [[nodiscard]] FrameSchedule* UMBRA_NULLABLE
  AwaitFrame(std::uint64_t number, const std::function<void()>& idle = {})
      UMBRA_EXCLUDES(mutex_);
  // Whether the frame of number `number` is added, or the schedule closed.
  [[nodiscard]] bool IsAddedOrClosed(std::uint64_t number) const
      UMBRA_REQUIRES(mutex_);
  // The frame of number `number`, which is added and not finished; null
  // when it is not added.
  [[nodiscard]] FrameSchedule* UMBRA_NULLABLE FrameAt(std::uint64_t number)
      UMBRA_REQUIRES(mutex_);
  // Rings the bell of the remote workers, if any, which a device that waits
  // for its next frame waits on: what it waits for has changed.
  void Ring();
  // Has `device`, the `index`th, which renders one product at a time and
  // holds frame `held`, before its `next`th product there, come back for
  // the passes returned to each product it has left, while there are, of
  // its frame or of the one before, which it rebuilds its render data to
  // when no other such device is still on it
  // (docs/adr/0027-devices-run-one-frame-ahead.md).
  void GoBack(std::size_t index, device::Device& device, std::uint64_t held,
              std::size_t next) UMBRA_EXCLUDES(mutex_);
  // The oldest product `index`th device has left, of frame `held` before
  // its `next`th product, or of the frame before when no other device that
  // renders one product at a time is still on it, with passes returned;
  // reentered, so that its frame stays.
  [[nodiscard]] Revisit FindReturned(std::size_t index, std::uint64_t held,
                                     std::size_t next) UMBRA_EXCLUDES(mutex_);
  // Has `device`, the `index`th, which holds frame `held`, render the
  // passes returned to the product of `revisit`, which it has reentered,
  // rebuilt to the product's frame first when it is earlier, and moved
  // forward again after. It keeps its first error (Fail) before it leaves
  // the product, as RenderOn, which halts the render.
  void RenderReturned(std::size_t index, device::Device& device,
                      std::uint64_t held, const Revisit& revisit)
      UMBRA_EXCLUDES(mutex_);
  // Whether a device other than the `index`th, that renders one product at
  // a time, has not left frame `number` yet.
  [[nodiscard]] bool IsHeldByAnother(std::size_t index,
                                     std::uint64_t number) const
      UMBRA_REQUIRES(mutex_);
  // Has `device`, the `index`th, commit `frame`, unless the render is
  // halted, and count its commit.
  void CommitTo(FrameSchedule& frame, std::size_t index, device::Device& device)
      UMBRA_EXCLUDES(mutex_);
  // Has `device`, the `index`th, enter `frame`, of number `number`, once
  // its commit is counted, and render its products, on `lanes` when it
  // renders several at once, or leave them as its commit says. One that
  // renders one product at a time comes back, before each product, for
  // the passes returned to those it has left (GoBack).
  void RenderIn(FrameSchedule& frame, std::size_t index, device::Device& device,
                Lanes& lanes, std::uint64_t number) UMBRA_EXCLUDES(mutex_);
  // Commits every frame added on `device`, the `index`th, as soon as it is
  // added, until the schedule is closed and the device has committed every
  // frame added: for a device that renders several products at once, whose
  // thread may wait for room for a product of the frame before.
  void CommitEach(std::size_t index, device::Device& device)
      UMBRA_EXCLUDES(mutex_);
  // Keeps `error`, the `index`th device's, unless it has one already, and
  // halts the render.
  void Fail(std::size_t index, Error error) UMBRA_EXCLUDES(mutex_);

  // The devices, in their order.
  std::span<device::Device* const> devices_;
  // The remote workers among them, if any, whose passes returned the
  // others come back for.
  device::RemoteWorkers* UMBRA_NULLABLE remote_;
  // Whether the render is halted.
  std::atomic<bool> halted_{false};
  // Guards everything below.
  std::mutex mutex_;
  // Woken as a frame is added, and as the schedule closes; a device that
  // comes back for returned passes as it waits waits on the remote
  // workers' bell instead, which rings then too.
  std::condition_variable_any added_;
  // The frames added and not finished, the oldest first; each never moves.
  std::deque<std::unique_ptr<FrameSchedule>> frames_ UMBRA_GUARDED_BY(mutex_);
  // The number of the oldest of them: the frames finished.
  std::uint64_t finished_ UMBRA_GUARDED_BY(mutex_) = 0;
  // See State.
  State state_ UMBRA_GUARDED_BY(mutex_) = State::kOpen;
  // The frames each device has left, every product of them, in their
  // order.
  std::vector<std::uint64_t> left_ UMBRA_GUARDED_BY(mutex_);
  // Each device's first error, in their order.
  std::vector<std::optional<Error>> errors_ UMBRA_GUARDED_BY(mutex_);
};

void FramePipeline::Schedule::RenderOn(device::Device& device) {
  const std::size_t index = IndexOf(devices_, device);
  // Joined as the device's thread returns, once every frame is left.
  Lanes lanes;
  // A device that renders several products at once commits each frame on
  // a thread of its own, joined before the lanes.
  std::optional<std::jthread> committing;
  const bool several = device.remote_workers() != nullptr;
  if (several) {
    committing.emplace([this, index, &device] { CommitEach(index, device); });
  }
  for (std::uint64_t number = 0;; ++number) {
    // Between frames, a device that renders one product at a time comes
    // back for passes returned to the frame it left last.
    const std::function<void()> idle =
        several || number == 0 || remote_ == nullptr
            ? std::function<void()>()
            : [this, index, &device, number] {
                GoBack(index, device, number - 1, kAllProducts);
              };
    FrameSchedule* const UMBRA_NULLABLE frame = AwaitFrame(number, idle);
    if (frame == nullptr) {
      return;
    }
    if (!several) {
      CommitTo(*frame, index, device);
    }
    RenderIn(*frame, index, device, lanes, number);
    {
      const std::scoped_lock lock(mutex_);
      left_.at(index) = number + 1;
    }
    // Another device may come back to that frame now (FindReturned).
    Ring();
  }
}

device::RemoteWorkers* UMBRA_NULLABLE
FramePipeline::Schedule::RemoteOf(std::span<device::Device* const> devices) {
  for (device::Device* const device : devices) {
    if (device::RemoteWorkers* const UMBRA_NULLABLE remote =
            device->remote_workers();
        remote != nullptr) {
      return remote;
    }
  }
  return nullptr;
}

void FramePipeline::Schedule::GoBack(std::size_t index, device::Device& device,
                                     std::uint64_t held, std::size_t next) {
  if (remote_ == nullptr) {
    return;
  }
  while (!halted_.load(std::memory_order_acquire)) {
    const Revisit revisit = FindReturned(index, held, next);
    if (revisit.frame == nullptr) {
      return;
    }
    // A failure halts the render, which ends the loop.
    RenderReturned(index, device, held, revisit);
  }
}

void FramePipeline::Schedule::RenderReturned(std::size_t index,
                                             device::Device& device,
                                             std::uint64_t held,
                                             const Revisit& revisit) {
  FrameSchedule& back = *revisit.frame;
  const auto frame = static_cast<std::uint32_t>(held);
  // Its render data holds a later frame than the product's: no device
  // holds the product's frame any more, so it is rebuilt from that frame's
  // snapshot, then moved forward again.
  const bool rebuilt = revisit.number < held;
  if (rebuilt) {
    if (auto rebuild =
            remote_->RebuildTo(back.PassesOf(revisit.product), device, frame);
        !rebuild.has_value()) {
      Fail(index, std::move(rebuild.error()));
      back.LeaveFailed(revisit.product);
      return;
    }
  }
  bool failed = false;
  back.Revisit(revisit.product, index, device,
               [this, index, &failed](Error error) {
                 failed = true;
                 Fail(index, std::move(error));
               });
  if (!rebuilt || failed) {
    return;
  }
  if (auto moved = remote_->MoveForward(device, frame); !moved.has_value()) {
    Fail(index, std::move(moved.error()));
  }
}

bool FramePipeline::Schedule::IsHeldByAnother(std::size_t index,
                                              std::uint64_t number) const {
  for (std::size_t other = 0; other < left_.size(); ++other) {
    if (other != index && At(devices_, other)->remote_workers() == nullptr &&
        left_.at(other) <= number) {
      return true;
    }
  }
  return false;
}

FramePipeline::Schedule::Revisit FramePipeline::Schedule::FindReturned(
    std::size_t index, std::uint64_t held, std::size_t next) {
  const std::scoped_lock lock(mutex_);
  for (std::size_t at = 0; at < frames_.size(); ++at) {
    const std::uint64_t number = finished_ + at;
    if (number > held) {
      break;
    }
    // Another device that renders one product at a time is still on an
    // earlier frame, and comes back for its passes without a rebuild.
    if (number < held && IsHeldByAnother(index, number)) {
      continue;
    }
    FrameSchedule& frame = *frames_.at(at);
    // Under the schedule's lock, which the frame's finish takes before it
    // forgets the frame.
    if (const std::optional<std::size_t> product = frame.ReenterReturned(
            number == held ? next : kAllProducts, *remote_);
        product.has_value()) {
      return {.frame = &frame, .number = number, .product = *product};
    }
  }
  return {};
}

void FramePipeline::Schedule::CommitEach(std::size_t index,
                                         device::Device& device) {
  core::ConfigureThread("commit");
  for (std::uint64_t number = 0;; ++number) {
    FrameSchedule* const UMBRA_NULLABLE frame = AwaitFrame(number);
    if (frame == nullptr) {
      return;
    }
    CommitTo(*frame, index, device);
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
    // A device the frame does not fit sits it out, which is no failure.
    if (committed.error().code() == ErrorCode::kResourceExhausted) {
      UMBRA_LOG_INFO(kDevice, "{} sits the frame out: {}", device.name(),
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
                                       device::Device& device, Lanes& lanes,
                                       std::uint64_t number) {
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
  frame.RenderOn(
      index, device, lanes,
      [this, index](Error error) { Fail(index, std::move(error)); },
      [this, index, &device, number](std::size_t next) {
        GoBack(index, device, number, next);
      });
}

FrameSchedule* UMBRA_NULLABLE FramePipeline::Schedule::AwaitFrame(
    std::uint64_t number, const std::function<void()>& idle) {
  if (!idle || remote_ == nullptr) {
    const std::scoped_lock lock(mutex_);
    while (!IsAddedOrClosed(number)) {
      added_.wait(mutex_);
    }
    return FrameAt(number);
  }
  // The bell rings as passes come back, and as a frame is added, a device
  // leaves a frame or the schedule closes: everything the look and `idle`
  // look at. Read before them, so that what they miss ends the wait at
  // once; `idle` takes the lock itself.
  const core::Bell& bell = remote_->return_bell();
  for (;;) {
    const std::uint32_t seen = bell.rings();
    // Locked and unlocked by hand, around the idle call, which takes it.
    mutex_.lock();
    if (IsAddedOrClosed(number)) {
      FrameSchedule* const UMBRA_NULLABLE frame = FrameAt(number);
      mutex_.unlock();
      return frame;
    }
    mutex_.unlock();
    idle();
    bell.AwaitRingAfter(seen);
  }
}

bool FramePipeline::Schedule::IsAddedOrClosed(std::uint64_t number) const {
  return number < finished_ + frames_.size() || state_ != State::kOpen;
}

FrameSchedule* UMBRA_NULLABLE
FramePipeline::Schedule::FrameAt(std::uint64_t number) {
  if (number >= finished_ + frames_.size()) {
    return nullptr;
  }
  // A frame is finished only once every device has left it and counted its
  // commit, so `number`, which the device that asks has not entered, is not
  // finished.
  return frames_.at(static_cast<std::size_t>(number - finished_)).get();
}

void FramePipeline::Schedule::Ring() {
  if (remote_ != nullptr) {
    remote_->return_bell().Ring();
  }
}

void FramePipeline::Schedule::Add(std::span<const ProductRender> products,
                                  ProductEvents& events) {
  {
    const std::scoped_lock lock(mutex_);
    // Nothing else keeps a device from running two frames ahead: a device
    // that has left every frame added enters the next one at once.
    if (frames_.size() >= kFramesInProgress) {
      core::Log(core::LogLevel::kFatal, core::LogComponent::kDevice,
                std::format("frame {} added while {} frames are not finished",
                            finished_ + frames_.size(), frames_.size()));
      std::abort();
    }
    frames_.push_back(std::make_unique<FrameSchedule>(
        products, events,
        static_cast<std::uint32_t>(finished_ + frames_.size()),
        devices_.size()));
    if (halted_.load(std::memory_order_acquire)) {
      frames_.back()->Halt();
    }
  }
  added_.notify_all();
  Ring();
}

void FramePipeline::Schedule::AwaitCommitted() {
  FrameSchedule* UMBRA_NULLABLE last = nullptr;
  {
    const std::scoped_lock lock(mutex_);
    if (!frames_.empty()) {
      last = frames_.back().get();
    }
  }
  // Only the calling thread, which waits here, forgets a frame.
  if (last != nullptr) {
    last->AwaitCommitted();
  }
}

std::expected<void, Error> FramePipeline::Schedule::FinishOldest() {
  FrameSchedule* UMBRA_NULLABLE oldest = nullptr;
  {
    const std::scoped_lock lock(mutex_);
    if (!frames_.empty()) {
      oldest = frames_.front().get();
    }
  }
  if (oldest == nullptr) {
    return std::unexpected(
        Error(ErrorCode::kInternal, "no frame is left to finish"));
  }
  oldest->FinishInOrder();
  // A frame with no product is left by entering it alone.
  oldest->AwaitEntered();
  const std::scoped_lock lock(mutex_);
  frames_.pop_front();
  ++finished_;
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
  {
    // Under the lock, so that no frame is forgotten while it is halted.
    const std::scoped_lock lock(mutex_);
    for (const std::unique_ptr<FrameSchedule>& frame : frames_) {
      frame->Halt();
    }
  }
  // Once every counter is stopped.
  if (remote_ != nullptr) {
    remote_->Halt();
  }
}

void FramePipeline::Schedule::Close() {
  Halt();
  {
    const std::scoped_lock lock(mutex_);
    state_ = State::kClosed;
  }
  added_.notify_all();
  Ring();
}

FramePipeline::FramePipeline(std::span<device::Device* const> devices,
                             const RunControl* UMBRA_NULLABLE control)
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
      }) {
  if (control == nullptr) {
    return;
  }
  // Polls until the pipeline is destroyed.
  stop_watch_.emplace(WatchStop, std::cref(*control), std::ref(*schedule_));
}

void FramePipeline::WatchStop(const std::stop_token& stop,
                              const RunControl& control, Schedule& schedule) {
  core::ConfigureThread("stop-watch");
  std::mutex mutex;
  std::condition_variable_any wake;
  std::unique_lock lock(mutex);
  while (!stop.stop_requested()) {
    if (control.requested() != RunStop::kNone) {
      schedule.Halt();
      return;
    }
    wake.wait_for(lock, stop, kStopPoll, [] { return false; });
  }
}

FramePipeline::~FramePipeline() {
  stop_watch_.reset();
  schedule_->Close();
  rendering_.join();
}

void FramePipeline::Add(std::span<const ProductRender> products,
                        ProductEvents& events) {
  schedule_->Add(products, events);
}

void FramePipeline::AwaitCommitted() { schedule_->AwaitCommitted(); }

std::expected<void, Error> FramePipeline::FinishOldest() {
  return schedule_->FinishOldest();
}

}  // namespace umbra::delegate::internal
