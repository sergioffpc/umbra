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
// 5. A device that can sit out does so instead, under the schedule's lock,
//    while its product's passes go back and another device is in the run
//    (Schedule::Fail). Its device lost its passes as its render failed.
//    a. It counts itself out of the run, and warns why.
//    b. It leaves its product and every later one, as rendered, and halts
//       nothing. The other devices render the passes that go back.
//    c. At every later frame, it tells the events that it sits out, in place
//       of its commit, and leaves the frame's products unstarted.
//    A device that runs out of memory at a commit counts out of the run
//    too. So the last device in the run halts the render as it fails.
// 6. The calling thread finishes the frame's products in order. For each:
//    a. It waits until the product has started or every device has left it.
//    b. It tells the events that the product is the oldest, if it started.
//    c. It waits until every device has left the product.
//    d. It tells the events that the product is finished, and how it ended.
//    Then it waits until every device has entered the frame, the last touch
//    of a frame with no product. It forgets the frame, which no device reads.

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
#include "umbra/contract/pass/pass_counter.h"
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
    // The device ran out of memory at a commit. The events still have it
    // commit each frame, and it sits each out.
    kOutOfMemory,
    // The device failed as it rendered. It sits out every later frame
    // without a commit (ProductEvents::SitsOut).
    kFailed,
  };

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
  // Handles the failed render of `render` on `device`, the `index`th, with
  // `error`. The device sits out when CanSitOut says so. Otherwise the
  // render halts, as Fail does.
  [[nodiscard]] Failure Fail(DeviceIndex index, const Device& device,
                             const ProductRender& render, Error error)
      UMBRA_EXCLUDES(mutex_);
  // The standing of the `index`th device, and a new one for it.
  [[nodiscard]] Standing StandingOf(DeviceIndex index) const
      UMBRA_EXCLUDES(mutex_);
  void Stand(DeviceIndex index, Standing standing) UMBRA_EXCLUDES(mutex_);
  // Whether `device`, the `index`th, may sit out now that its render of
  // `render` failed with `error`. It may when it can sit out, `error` is
  // not "out of memory", its product's passes go back, the render is not
  // halted, and another device is in the run.
  [[nodiscard]] bool CanSitOut(DeviceIndex index, const Device& device,
                               const ProductRender& render,
                               const Error& error) const UMBRA_REQUIRES(mutex_);

  // The devices, in the order the constructor gave.
  std::span<Device* const> devices_;
  // Whether the render is halted.
  std::atomic<bool> halted_{false};
  // Guards everything below.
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
  if (StandingOf(index) == Standing::kFailed) {
    frame.events().SitsOut(device);
    frame.CountCommitted(index, FrameSchedule::Entry::kLeaves);
    return;
  }
  if (auto committed = frame.events().Commit(device); !committed.has_value()) {
    // A device that ran out of memory sits the frame out, which is no
    // failure. The frames in progress warned once as it ran out.
    if (committed.error().code() == ErrorCode::kResourceExhausted) {
      UMBRA_LOG_DEBUG(kDevice, "{} sits the frame out: {}", device.name(),
                      committed.error().message());
      Stand(index, Standing::kOutOfMemory);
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
  frame.RenderOn(
      index, device,
      [this, index, &device](Error error, const ProductRender& render) {
        return Fail(index, device, render, std::move(error));
      });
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

FramePipeline::Schedule::Standing FramePipeline::Schedule::StandingOf(
    DeviceIndex index) const {
  const std::scoped_lock lock(mutex_);
  return standings_.at(index.Position());
}

void FramePipeline::Schedule::Stand(DeviceIndex index, Standing standing) {
  const std::scoped_lock lock(mutex_);
  standings_.at(index.Position()) = standing;
}

bool FramePipeline::Schedule::CanSitOut(DeviceIndex index, const Device& device,
                                        const ProductRender& render,
                                        const Error& error) const {
  if (!device.CanSitOut() || error.code() == ErrorCode::kResourceExhausted ||
      !render.passes->CanTakeBack() ||
      halted_.load(std::memory_order_acquire)) {
    return false;
  }
  for (std::size_t other = 0; other < standings_.size(); ++other) {
    if (other != index.Position() && standings_.at(other) == Standing::kInRun) {
      return true;
    }
  }
  return false;
}

Failure FramePipeline::Schedule::Fail(DeviceIndex index, const Device& device,
                                      const ProductRender& render,
                                      Error error) {
  {
    const std::scoped_lock lock(mutex_);
    if (CanSitOut(index, device, render, error)) {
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
