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
//    it commits the frame (ProductEvents::Commit) and counts itself
//    committed, then renders the frame's products in order; once halted, it
//    leaves every product of each frame it reaches unstarted, and still
//    counts itself, so that no wait for its commit lasts.
// 2. In a frame, before a product, a device looks whether the frame is
//    halted, or the product's counter stopped, and leaves the product
//    unstarted if so. Otherwise the first device to reach the product tells
//    the events it starts, under the product's std::call_once, so every
//    other device waits for that call before rendering it; then it marks
//    its watch begun, renders, reads the clock and its workers' figures,
//    marks its watch done, and leaves the product.
// 3. Leaving a product, under the frame's lock, counts one device fewer on
//    it, and wakes the calling thread, still under the lock, since that
//    thread may destroy the frame as soon as the last device has left; the
//    last to leave reads the clock as the product's end.
// 4. A device that fails keeps its first error, then halts the render: it
//    marks every frame halted, so that no device starts another product,
//    then stops the counter of every product not finished, so that every
//    device finishes the batch it renders; it leaves its product failed,
//    and every later product of the frame unstarted.
// 5. With a run control, a host thread of its own polls it every few tens
//    of milliseconds, and halts the render as a failure does once the run
//    is asked to stop.
// 6. The calling thread finishes the oldest frame, its products in order:
//    it waits until the product has started or every device has left it,
//    tells the events it is the oldest if it started, waits until every
//    device has left it, then tells the events it is finished, and how it
//    ended. Then it forgets the frame, which no device reads any more.

#include "frame_render.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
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
#include "umbra/core/error.h"
#include "umbra/core/floating_point.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/device/device.h"
#include "umbra/device/device_threads.h"

namespace umbra::delegate::internal {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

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

// Where the devices are in one frame's products, shared by every device's
// thread and the calling thread.
class FrameSchedule {
 public:
  // The schedule of `products` on `devices` devices, which tells `events`,
  // and halts the whole render through `halt` when a device fails; all
  // outlive it.
  FrameSchedule(std::span<const ProductRender> products
                    UMBRA_LIFETIME_CAPTURE_BY_THIS,
                ProductEvents& events UMBRA_LIFETIME_CAPTURE_BY_THIS,
                std::size_t devices, std::function<void()> halt)
      : products_(products),
        events_(&events),
        devices_(devices),
        halt_(std::move(halt)),
        starts_(products.size()),
        slots_(products.size(), Slot{
                                    .left = devices,
                                    .stage = Stage::kWaiting,
                                    .end = ProductEnd::kNotStarted,
                                    .returned = {},
                                }) {}

  // The events the frame tells.
  [[nodiscard]] ProductEvents& events() const { return *events_; }
  // Whether the frame has a product for the devices to render.
  [[nodiscard]] bool HasProducts() const { return !products_.empty(); }

  // Renders the products, in order, on `device`, the `index`th, until the
  // frame is halted; fails with the device's first error, once it has
  // halted the render, before it leaves the product it failed.
  std::expected<void, Error> RenderOn(std::size_t index, device::Device& device)
      UMBRA_EXCLUDES(mutex_);

  // One device leaves every product it has not started: the render is
  // halted, or its commit failed.
  void LeaveAll() UMBRA_EXCLUDES(mutex_);

  // Halts the frame: no device starts another product, and the counter of
  // every product not finished is stopped; a finished product's render,
  // its counter included, may be gone. Callable from any thread, once or
  // more.
  void Halt() UMBRA_EXCLUDES(mutex_);

  // One device more has committed the frame, or never will.
  void CountCommitted() UMBRA_EXCLUDES(mutex_);

  // Waits until every device has committed the frame, or never will.
  void AwaitCommitted() UMBRA_EXCLUDES(mutex_);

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
    // The product and every one after it: the frame is halted.
    kEveryProductLeft,
  };

  // Starts the `index`th product, unless a device has started it already;
  // returns once it has started.
  void Start(std::size_t index) UMBRA_EXCLUDES(mutex_);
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
  std::span<const ProductRender> products_;
  ProductEvents* events_;
  std::size_t devices_;
  std::function<void()> halt_;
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
};

std::expected<void, Error> FrameSchedule::RenderOn(std::size_t index,
                                                   device::Device& device) {
  // Read once: the frame may be gone as soon as the device has left its
  // last product.
  const std::span<const ProductRender> products = products_;
  for (std::size_t product = 0; product < products.size(); ++product) {
    const ProductRender& render = At(products, product);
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
      halt_();
      static_cast<void>(LeaveFrom(product, Outcome::kFailed));
      return rendered;
    }
    if (LeaveFrom(product, Outcome::kRendered) == Left::kEveryProductLeft) {
      return {};
    }
  }
  return {};
}

void FrameSchedule::LeaveAll() {
  if (!products_.empty()) {
    static_cast<void>(LeaveFrom(0, Outcome::kRendered));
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

FrameSchedule::Left FrameSchedule::LeaveFrom(std::size_t index,
                                             Outcome outcome) {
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

void FrameSchedule::CountCommitted() {
  const std::scoped_lock lock(mutex_);
  ++committed_;
  changed_.notify_all();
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
      : devices_(devices), errors_(devices.size()) {}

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

  // Halts every frame added, and every frame added from now on. Callable
  // from any thread, once or more.
  void Halt() UMBRA_EXCLUDES(mutex_);

  // Halts the render, and has each device's thread return once it has left
  // every frame added.
  void Close() UMBRA_EXCLUDES(mutex_);

 private:
  // Whether more frames may come.
  enum class State : std::uint8_t { kOpen, kClosed };

  // Waits until the frame of number `number`, counted from 0 in the order
  // added, is added; null once the schedule is closed without it.
  [[nodiscard]] FrameSchedule* UMBRA_NULLABLE AwaitFrame(std::uint64_t number)
      UMBRA_EXCLUDES(mutex_);
  // Has `device`, the `index`th, commit `frame` and render it, unless the
  // render is halted.
  void Enter(FrameSchedule& frame, std::size_t index, device::Device& device)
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
  // The frames added and not finished, the oldest first; each never moves.
  std::deque<std::unique_ptr<FrameSchedule>> frames_ UMBRA_GUARDED_BY(mutex_);
  // The number of the oldest of them: the frames finished.
  std::uint64_t finished_ UMBRA_GUARDED_BY(mutex_) = 0;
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
    Enter(*frame, index, device);
  }
}

void FramePipeline::Schedule::Enter(FrameSchedule& frame, std::size_t index,
                                    device::Device& device) {
  // The frame is finished, and destroyed, once every device has counted
  // its commit and left every product: whichever of the two a device does
  // last is its last touch of the frame.
  if (halted_.load(std::memory_order_acquire)) {
    frame.LeaveAll();
    frame.CountCommitted();
    return;
  }
  auto committed = frame.events().Commit(device);
  if (!committed.has_value()) {
    Fail(index, std::move(committed.error()));
    frame.LeaveAll();
    frame.CountCommitted();
    return;
  }
  if (!frame.HasProducts()) {
    frame.CountCommitted();
    return;
  }
  // Counted before the render, so that the host waits on the commit alone.
  frame.CountCommitted();
  if (auto rendered = frame.RenderOn(index, device); !rendered.has_value()) {
    Fail(index, std::move(rendered.error()));
  }
}

FrameSchedule* UMBRA_NULLABLE
FramePipeline::Schedule::AwaitFrame(std::uint64_t number) {
  const std::scoped_lock lock(mutex_);
  while (number >= finished_ + frames_.size() && state_ == State::kOpen) {
    added_.wait(mutex_);
  }
  if (number >= finished_ + frames_.size()) {
    return nullptr;
  }
  // A frame is finished only once every device has left it and counted its
  // commit, so `number`, which this device has not entered, is not
  // finished.
  return frames_.at(static_cast<std::size_t>(number - finished_)).get();
}

void FramePipeline::Schedule::Add(std::span<const ProductRender> products,
                                  ProductEvents& events) {
  {
    const std::scoped_lock lock(mutex_);
    frames_.push_back(std::make_unique<FrameSchedule>(
        products, events, devices_.size(), [this] { Halt(); }));
    if (halted_.load(std::memory_order_acquire)) {
      frames_.back()->Halt();
    }
  }
  added_.notify_all();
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
  // A device may count its commit after it has left every product, or
  // count it with no product to leave.
  oldest->AwaitCommitted();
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
  // Under the lock, so that no frame is forgotten while it is halted.
  const std::scoped_lock lock(mutex_);
  for (const std::unique_ptr<FrameSchedule>& frame : frames_) {
    frame->Halt();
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

FramePipeline::FramePipeline(std::span<device::Device* const> devices,
                             const RunControl* UMBRA_NULLABLE control)
    : schedule_(std::make_unique<Schedule>(devices)),
      rendering_([schedule = schedule_.get(), devices] {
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

std::expected<void, Error> RenderProducts(
    std::span<device::Device* const> devices,
    std::span<const ProductRender> products,
    const RunControl* UMBRA_NULLABLE control, ProductEvents& events) {
  FramePipeline pipeline(devices, control);
  pipeline.Add(products, events);
  return pipeline.FinishOldest();
}

}  // namespace umbra::delegate::internal
