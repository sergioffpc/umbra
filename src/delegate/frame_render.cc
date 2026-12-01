// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the devices render a frame's products, each moving on to the next
// product on its own (see src/delegate/frame_render.h).
//
// 1. One host thread per device (device::OnEachDevice), itself run from a
//    thread of its own so that the calling thread is free to finish the
//    products: each device's thread goes through the products in order.
//    Before a product, it looks whether the frame is halted, or the
//    product's counter stopped, and leaves the product unstarted if so.
//    Otherwise the first device to reach the product tells the events it
//    starts, under the product's std::call_once, so every other device
//    waits for that call before rendering it; then it marks its watch
//    begun, renders, reads the clock and its workers' figures, marks its
//    watch done, and leaves the product.
// 2. Leaving a product, under the schedule's lock, counts one device fewer
//    on it, and wakes the calling thread; the last to leave reads the
//    clock as the product's end.
// 3. A device that fails halts the frame: it marks the halt, so that no
//    device starts another product, then stops every product's counter, so
//    that every device finishes the batch it renders; it leaves its product
//    failed, and every later product unstarted.
// 4. With a run control, a host thread of its own polls it every few tens
//    of milliseconds, and halts the frame as a failure does once the run is
//    asked to stop.
// 5. The calling thread takes the products in order: it waits until the
//    product has started or every device has left it, tells the events it
//    is the oldest if it started, waits until every device has left it,
//    then tells the events it is finished, and how it ended.

#include "frame_render.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <iterator>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <stop_token>
#include <thread>
#include <vector>

#include "frame_progress.h"
#include "umbra/core/error.h"
#include "umbra/core/floating_point.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/device/device.h"
#include "umbra/device/device_threads.h"

namespace umbra::delegate::internal {
namespace {

using ::umbra::core::Error;

// How often the watch of a run control looks whether the run is asked to
// stop: often enough that a signal stops the devices within a batch or so,
// rarely enough to cost nothing.
constexpr std::chrono::milliseconds kStopPoll{20};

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

// Where the devices are in the frame's products, shared by every device's
// thread, the run control's watch and the calling thread.
class Schedule {
 public:
  // The schedule of `products` on `devices`, which tells `events`; all
  // outlive it.
  Schedule(
      std::span<device::Device* const> devices UMBRA_LIFETIME_CAPTURE_BY_THIS,
      std::span<const ProductRender> products UMBRA_LIFETIME_CAPTURE_BY_THIS,
      ProductEvents& events UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : devices_(devices),
        products_(products),
        events_(&events),
        starts_(products.size()),
        slots_(products.size(), Slot{
                                    .left = devices.size(),
                                    .stage = Stage::kWaiting,
                                    .end = ProductEnd::kNotStarted,
                                    .returned = {},
                                }) {}

  // Renders the products, in order, on `device`, until the frame is halted;
  // fails with the device's first error, which halts it.
  std::expected<void, Error> RenderOn(device::Device& device)
      UMBRA_EXCLUDES(mutex_);

  // Halts the frame: no device starts another product, and the counter of
  // every product not finished is stopped; a finished product's render,
  // its counter included, may be gone. Callable from any thread, once or
  // more.
  void Halt() UMBRA_EXCLUDES(mutex_);

  // Takes the products in order on the calling thread: tells the events
  // each is the oldest, once started, then finished, once every device has
  // left it.
  void FinishInOrder() UMBRA_EXCLUDES(mutex_);

  // Renders on every device at once, each on a host thread of its own,
  // until each is done; fails as device::OnEachDevice does.
  std::expected<void, Error> RenderOnEach();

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

  // Starts the `index`th product, unless a device has started it already;
  // returns once it has started.
  void Start(std::size_t index) UMBRA_EXCLUDES(mutex_);
  // What a device left.
  enum class Left : std::uint8_t {
    // The product it rendered: it takes the next.
    kOneProduct,
    // The product and every one after it: the frame is halted.
    kEveryProductLeft,
  };
  // One device leaves the `index`th product, its render having gone as
  // `outcome`, and every product after it when it failed or the frame is
  // halted.
  [[nodiscard]] Left LeaveFrom(std::size_t index, Outcome outcome)
      UMBRA_EXCLUDES(mutex_);
  // Waits until the `index`th product has started, or every device has left
  // it; gives its stage then.
  [[nodiscard]] Stage AwaitStart(std::size_t index) UMBRA_EXCLUDES(mutex_);
  // Waits until every device has left the `index`th product, and gives its
  // slot then.
  [[nodiscard]] Slot AwaitLeft(std::size_t index) UMBRA_EXCLUDES(mutex_);

  // What the constructor gave.
  std::span<device::Device* const> devices_;
  std::span<const ProductRender> products_;
  ProductEvents* events_;
  // Each product's start, once.
  std::vector<std::once_flag> starts_;
  // Whether the frame is halted: set before the counters are stopped, so a
  // device that sees a counter not stopped yet still sees the halt.
  std::atomic<bool> halted_{false};
  // Guards the slots.
  std::mutex mutex_;
  // Woken whenever a slot changes.
  std::condition_variable_any changed_;
  // One per product, in their order.
  std::vector<Slot> slots_ UMBRA_GUARDED_BY(mutex_);
};

std::expected<void, Error> Schedule::RenderOn(device::Device& device) {
  const std::size_t index = IndexOf(devices_, device);
  for (std::size_t product = 0; product < products_.size(); ++product) {
    const ProductRender& render = At(products_, product);
    if (halted_.load(std::memory_order_acquire) || render.passes->IsStopped()) {
      static_cast<void>(LeaveFrom(product, Outcome::kRendered));
      return {};
    }
    Start(product);
    DeviceWatch& watch = At(render.watches, index);
    DeviceRun& run = At(render.runs, index);
    watch.begun.store(true, std::memory_order_release);
    const auto start = std::chrono::steady_clock::now();
    auto rendered = device.Render(*render.frame, *render.passes,
                                  At(render.films, index), run.batches);
    run.time = std::chrono::steady_clock::now() - start;
    run.workers = device.last_render_workers();
    watch.done.store(true, std::memory_order_release);
    if (!rendered.has_value()) {
      Halt();
      static_cast<void>(LeaveFrom(product, Outcome::kFailed));
      return rendered;
    }
    if (LeaveFrom(product, Outcome::kRendered) == Left::kEveryProductLeft) {
      return {};
    }
  }
  return {};
}

void Schedule::Start(std::size_t index) {
  std::call_once(At(std::span(starts_), index), [this, index] {
    events_->Started(index);
    {
      const std::scoped_lock lock(mutex_);
      slots_.at(index).stage = Stage::kStarted;
    }
    changed_.notify_all();
  });
}

Schedule::Left Schedule::LeaveFrom(std::size_t index, Outcome outcome) {
  // A device that renders the product leaves it alone; one that stops
  // leaves it and every product after it.
  const Left left = outcome == Outcome::kFailed ||
                            halted_.load(std::memory_order_acquire) ||
                            At(products_, index).passes->IsStopped()
                        ? Left::kEveryProductLeft
                        : Left::kOneProduct;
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
  {
    const std::scoped_lock lock(mutex_);
    if (outcome == Outcome::kFailed) {
      slots_.at(index).stage = Stage::kFailed;
    }
    const std::size_t end =
        left == Left::kEveryProductLeft ? slots_.size() : index + 1;
    for (std::size_t product = index; product < end; ++product) {
      leave(slots_.at(product), At(products_, product));
    }
  }
  changed_.notify_all();
  return left;
}

void Schedule::Halt() {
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

Schedule::Stage Schedule::AwaitStart(std::size_t index) {
  const std::scoped_lock lock(mutex_);
  while (slots_.at(index).stage == Stage::kWaiting &&
         slots_.at(index).left > 0) {
    changed_.wait(mutex_);
  }
  return slots_.at(index).stage;
}

Schedule::Slot Schedule::AwaitLeft(std::size_t index) {
  const std::scoped_lock lock(mutex_);
  while (slots_.at(index).left > 0) {
    changed_.wait(mutex_);
  }
  return slots_.at(index);
}

void Schedule::FinishInOrder() {
  for (std::size_t index = 0; index < products_.size(); ++index) {
    if (AwaitStart(index) != Stage::kWaiting) {
      events_->Oldest(index);
    }
    const Slot slot = AwaitLeft(index);
    events_->Finished(index, slot.end, slot.returned);
  }
}

std::expected<void, Error> Schedule::RenderOnEach() {
  return device::OnEachDevice(
      devices_, [this](device::Device& device) { return RenderOn(device); });
}

// Halts `schedule` once `control` asks the run to stop, polling it every
// kStopPoll until `stop` is requested.
void WatchStop(const std::stop_token& stop, const RunControl& control,
               Schedule& schedule) {
  core::ConfigureThreadFloatingPoint();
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

}  // namespace

std::expected<void, Error> RenderProducts(
    std::span<device::Device* const> devices,
    std::span<const ProductRender> products,
    const RunControl* UMBRA_NULLABLE control, ProductEvents& events) {
  Schedule schedule(devices, products, events);
  std::optional<std::jthread> stop_watch;
  if (control != nullptr) {
    stop_watch.emplace(WatchStop, std::cref(*control), std::ref(schedule));
  }
  std::expected<void, Error> rendered;
  std::jthread rendering(
      [&schedule, &rendered] { rendered = schedule.RenderOnEach(); });
  schedule.FinishInOrder();
  rendering.join();
  return rendered;
}

}  // namespace umbra::delegate::internal
