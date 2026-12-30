// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the frame pipeline runs its threads and halts a render.
// include/umbra/device/pipeline/frame_render.h says what the pipeline is for.
//
// Three kinds of thread work here:
//
//   thread           what it does
//   device-<n>       drives one device through every frame
//   frames           starts the threads of the devices, and waits for them
//   calling thread   adds the frames, and finishes them
//
// The thread "frames" is there because OnEachDevice returns only once every
// device is done. If the calling thread called it, no thread would be left to
// add the frames.
//
// 1. Each device's thread waits for the next frame, and takes these steps on
//    it:
//    a. The device commits the frame (ProductEvents::Commit), unless the render
//       is halted or the device sits out (step 6).
//    b. The device counts itself committed, with its entry: what it does in the
//       frame. It renders the products, leaves them unstarted, or does nothing
//       in a frame with no product.
//    c. It leaves them unstarted when the render is halted or its commit
//       failed. It does so too when the device ran out of memory at this
//       commit (kResourceExhausted). The device then sits out the rest of the
//       run, and halts nothing. Its standing and its count are one step under
//       the schedule's lock, so a device that reads the count reads the
//       standing too.
//    d. It enters the frame, takes its entry, and does it. The count of step b
//       comes before the render, so a caller that waits for the commits waits
//       for nothing else.
// 2. A device renders the products in order:
//    a. It checks whether the frame is halted, or the product's counter
//       stopped. If so, it leaves the product unstarted.
//    b. The first device to reach the product tells the events that it starts,
//       under the product's std::call_once. Every other device waits for that
//       call before it renders.
//    c. The device renders until its counter gives it no pass. If the product
//       is over, the device leaves it.
//    d. If the product is not over (contract::pass::ImageTileCounter::IsOver),
//    its
//       feed has no pass for now. The device does not leave it. It keeps it on
//       a list, to go back to.
//    e. After the last product, the device goes back to the list (GoBack). It
//       leaves the products that are over by now. It renders the first that
//       holds passes, or else waits in the first. It goes on until the list is
//       empty.
// 3. A device leaves a product under the frame's lock. It counts one device
//    fewer on the product, and wakes the calling thread before it lets go of
//    the lock. That thread may destroy the frame as soon as the last device has
//    left, so nothing of the frame may be touched after the lock. The time at
//    which the last device leaves is the product's end.
// 4. A device that fails keeps its first error, then halts the render:
//    a. It marks the frame halted, so no device starts another product.
//    b. It stops the counter of every product not finished, so every device
//       finishes the batch it renders and takes no other.
//    c. It leaves its product failed, and every later product unstarted.
//    d. Every frame added later is halted as it is added.
// 5. A device that can sit out does so instead (Schedule::Fail). Its render
//    told the counter the passes it lost before it failed, so they go back.
//    a. It waits until every device's commit of the frame is counted. Until
//       then, a device still in its commit may yet run out of memory, and
//       render nothing of the frame. The wait is off the hot path: the device
//       has failed, and renders nothing more.
//    b. It checks that another device renders the frame: its entry is
//       "renders", and it is still in the run. Then it counts itself out. Both
//       are one step under the schedule's lock. So when the last two GPUs fail
//       at once, the second finds no other device, and halts the render.
//    c. It warns why it sits out.
//    d. It leaves its product and every later one, and halts nothing. It leaves
//       its product as rendered, not as failed, because the other devices
//       render the passes that go back.
// 6. At every later frame, a device that sits out, because it ran out of
//    memory at a commit or failed as it rendered, gets no commit. It tells the
//    events that it sits out (ProductEvents::SitsOut), and leaves the frame's
//    products unstarted.
// 7. The calling thread finishes the frame's products in order. For each:
//    a. It waits until the product has started or every device has left it.
//    b. It tells the events that the product is the oldest, if it started.
//    c. It waits until every device has left the product.
//    d. It tells the events that the product is finished, and how it ended.
// 8. The calling thread waits until every device has entered the frame. That is
//    the last thing a device does with a frame that has no product. Then the
//    calling thread destroys the frame.

#include "umbra/device/pipeline/frame_render.h"

#include <algorithm>
#include <atomic>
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

#include "frame_schedule.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/thread/thread_setup.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/device/pipeline/device_threads.h"

namespace umbra::device::pipeline {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::quantity::DeviceIndex;
using ::umbra::base::quantity::ProductIndex;

// The position of `device` among `devices`.
DeviceIndex IndexOf(std::span<Device* const> devices, const Device& device) {
  return DeviceIndex(static_cast<std::uint32_t>(std::ranges::distance(
      devices.begin(), std::ranges::find(devices, &device))));
}

}  // namespace

// The frame added and not finished, if any, and where each device is in the
// frames. Every device's thread and the calling thread share it.
class FramePipeline::Schedule {
 public:
  // The schedule of `devices`, which outlive it. No device is started yet.
  explicit Schedule(
      std::span<Device* const> devices UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : devices_(devices),
        errors_(devices.size()),
        standings_(devices.size(), Standing::kInRun) {}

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

  // Whether a device is in the run.
  enum class Standing : std::uint8_t {
    // The device commits and renders each frame.
    kInRun,
    // The device ran out of memory at a commit. It sits out every later frame
    // without a commit (ProductEvents::SitsOut). It does not count as a
    // device that renders a frame.
    kOutOfMemory,
    // The device failed as it rendered. It sits out every later frame
    // without a commit, as kOutOfMemory does.
    kFailed,
  };

  // Waits until frame `number` is added, counted from 0 in the order added.
  // It returns null once the schedule is closed without that frame.
  [[nodiscard]] FrameSchedule* UMBRA_NULLABLE AwaitFrame(std::uint64_t number)
      UMBRA_EXCLUDES(mutex_);
  // Has `device`, the `index`th, commit `frame` unless the render is halted
  // or the device sits out. Then it counts the commit, whether the device
  // committed or not. A device that committed a frame of products then takes
  // the frame's guiding field (ProductEvents::Guide).
  void CommitTo(FrameSchedule& frame, DeviceIndex index, Device& device)
      UMBRA_EXCLUDES(mutex_);
  // Records that the `index`th device ran out of memory at its commit of
  // `frame`, and counts the commit. Both are one step under the lock.
  void CountOutOfMemory(FrameSchedule& frame, DeviceIndex index)
      UMBRA_EXCLUDES(mutex_);
  // Has `device`, the `index`th, enter `frame` once its commit is counted.
  // The device renders the products, or leaves them, as its entry says.
  void RenderIn(FrameSchedule& frame, DeviceIndex index, Device& device)
      UMBRA_EXCLUDES(mutex_);
  // Keeps `error` of the `index`th device, unless that device has one
  // already, and halts the render.
  void Fail(DeviceIndex index, Error error) UMBRA_EXCLUDES(mutex_);
  // Handles the failed render of `render` of `frame` on `device`, the
  // `index`th, with `error`. A device that CanSitOut allows waits until every
  // device's commit of `frame` is counted. It sits out when another device
  // renders `frame` (HasOtherRenderer). Otherwise the render halts, as Fail
  // does.
  [[nodiscard]] Failure Fail(FrameSchedule& frame, DeviceIndex index,
                             const Device& device, const ProductRender& render,
                             Error error) UMBRA_EXCLUDES(mutex_);
  // The standing of the `index`th device.
  [[nodiscard]] Standing StandingOf(DeviceIndex index) const
      UMBRA_EXCLUDES(mutex_);
  // Whether `device` may sit out now that its render of `render` failed with
  // `error`, as far as the device and the product tell. It may when it can
  // sit out, `error` is not "out of memory", and its product's passes go
  // back.
  [[nodiscard]] static bool CanSitOut(const Device& device,
                                      const ProductRender& render,
                                      const Error& error);
  // Whether a device other than the `index`th renders `frame`: its entry is
  // kRenders, and it is in the run. It is false once the render is halted.
  // Every device's commit of `frame` is counted before the call.
  [[nodiscard]] bool HasOtherRenderer(FrameSchedule& frame,
                                      DeviceIndex index) const
      UMBRA_REQUIRES(mutex_);

  // The devices, in the order the constructor gave.
  std::span<Device* const> devices_;
  // Whether the render is halted.
  std::atomic<bool> halted_{false};
  // Guards everything below. Add and Halt halt the frame under it, a commit
  // that runs out of memory is counted under it, a failed render reads the
  // frame's entries under it, and the schedule logs under it. So it comes
  // before the frame schedule's lock (frame_schedule.h), every lock that comes
  // after that one, and the log sink's (include/umbra/base/diagnostic/log.h).
  mutable std::mutex mutex_;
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
  // Each device's standing, in the devices' order.
  std::vector<Standing> standings_ UMBRA_GUARDED_BY(mutex_);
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
  if (StandingOf(index) != Standing::kInRun) {
    frame.events().SitsOut(device);
    frame.CountCommitted(index, FrameSchedule::Entry::kLeaves);
    return;
  }
  if (auto committed = frame.events().Commit(device); !committed.has_value()) {
    // A device that ran out of memory sits out the rest of the run, which is
    // no failure. The events warn as it runs out.
    if (committed.error().code() == ErrorCode::kResourceExhausted) {
      UMBRA_LOG_DEBUG(kDevice, "{} sits out the rest of the run: {}",
                      device.name(), committed.error().message());
      CountOutOfMemory(frame, index);
      return;
    }
    Fail(index, std::move(committed.error()));
    frame.CountCommitted(index, FrameSchedule::Entry::kLeaves);
    return;
  }
  // The count comes before the render, so the host waits on the commit alone.
  // The guiding field comes after the count, for the same reason: a device may
  // wait for it while the host syncs the next frame.
  if (!frame.HasProducts()) {
    frame.CountCommitted(index, FrameSchedule::Entry::kNothing);
    return;
  }
  frame.CountCommitted(index, FrameSchedule::Entry::kRenders);
  if (auto guided = frame.events().Guide(device); !guided.has_value()) {
    Fail(index, std::move(guided.error()));
  }
}

void FramePipeline::Schedule::RenderIn(FrameSchedule& frame, DeviceIndex index,
                                       Device& device) {
  // Read before the entry. A frame with no product may be destroyed after it.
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
      index, device,
      [this, &frame, index, &device](Error error, const ProductRender& render) {
        return Fail(frame, index, device, render, std::move(error));
      });
}

FrameSchedule* UMBRA_NULLABLE
FramePipeline::Schedule::AwaitFrame(std::uint64_t number) {
  const std::scoped_lock lock(mutex_);
  // The calling thread destroys a frame only once every device has entered it.
  // The device that asks here has not entered frame `number`. So once frame
  // `number` is added, `frame_` is that frame.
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
  // Only the calling thread destroys a frame, and it waits here. So the frame
  // lives without the lock.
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

FramePipeline::Schedule::Standing FramePipeline::Schedule::StandingOf(
    DeviceIndex index) const {
  const std::scoped_lock lock(mutex_);
  return standings_.at(index.Position());
}

void FramePipeline::Schedule::CountOutOfMemory(FrameSchedule& frame,
                                               DeviceIndex index) {
  // The frame's lock comes after the schedule's (frame_schedule.h).
  const std::scoped_lock lock(mutex_);
  standings_.at(index.Position()) = Standing::kOutOfMemory;
  frame.CountCommitted(index, FrameSchedule::Entry::kLeaves);
}

bool FramePipeline::Schedule::CanSitOut(const Device& device,
                                        const ProductRender& render,
                                        const Error& error) {
  return device.CanSitOut() && error.code() != ErrorCode::kResourceExhausted &&
         render.passes->CanTakeBack();
}

bool FramePipeline::Schedule::HasOtherRenderer(FrameSchedule& frame,
                                               DeviceIndex index) const {
  if (halted_.load(std::memory_order_acquire)) {
    return false;
  }
  for (DeviceIndex other; other.Position() < standings_.size(); ++other) {
    const std::optional<FrameSchedule::Entry> entry = frame.EntryOf(other);
    UMBRA_ASSERT(entry.has_value(),
                 "a failed render awaits every commit of its frame first");
    if (other != index && standings_.at(other.Position()) == Standing::kInRun &&
        entry == FrameSchedule::Entry::kRenders) {
      return true;
    }
  }
  return false;
}

Failure FramePipeline::Schedule::Fail(FrameSchedule& frame, DeviceIndex index,
                                      const Device& device,
                                      const ProductRender& render,
                                      Error error) {
  if (CanSitOut(device, render, error)) {
    // A device still in its commit may run out of memory, and render nothing
    // of the frame. So the device decides once every commit is counted.
    frame.AwaitCommitted();
    const std::scoped_lock lock(mutex_);
    if (HasOtherRenderer(frame, index)) {
      standings_.at(index.Position()) = Standing::kFailed;
      UMBRA_LOG_WARNING(kDevice,
                        "{} failed as it rendered: {}; it sits out the rest "
                        "of the run, and its passes go back",
                        device.name(), error.message());
      return Failure::kSitsOut;
    }
  }
  Fail(index, std::move(error));
  return Failure::kHalts;
}

void FramePipeline::Schedule::Halt() {
  halted_.store(true, std::memory_order_release);
  // Halt under the lock, so the calling thread does not destroy the frame
  // while it halts.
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
