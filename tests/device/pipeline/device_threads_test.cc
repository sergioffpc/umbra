// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of OnEachDevice, which drives every device from a host thread of its
// own (include/umbra/device/pipeline/device_threads.h). OnEachDevice is right
// when three properties hold:
//
// 1. Every device runs the work exactly once. So no device misses a commit or
//    renders twice.
// 2. Each device runs on its own thread, apart from the caller's. So the
//    devices can work at the same time.
// 3. When devices fail, the error is that of the first in the devices' order,
//    and names it. So the same failures always give the same error, whichever
//    thread ends first. A failure does not cut short the other devices.
//
// The devices here render nothing. Each records the thread that its commit runs
// on.

#include "umbra/device/pipeline/device_threads.h"

#include <gtest/gtest.h>

#include <array>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/device/pipeline/device.h"

namespace umbra::device::pipeline {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// A device whose commit records the thread it runs on, and fails with
// `failure` when it has one.
class RecordingDevice final : public Device {
 public:
  // A device called `name`. Its commit fails with `failure`, if any.
  RecordingDevice(std::string name, std::optional<Error> failure)
      : name_(std::move(name)), failure_(std::move(failure)) {}

  [[nodiscard]] std::string_view name() const UMBRA_LIFETIMEBOUND override {
    return name_;
  }

  [[nodiscard]] std::expected<void, Error> Commit(
      const contract::prim::ChangeSet& /*changes*/) override {
    ++commits_;
    thread_ = std::this_thread::get_id();
    if (failure_.has_value()) {
      return std::unexpected(*failure_);
    }
    return {};
  }

  // Renders nothing: these tests commit only.
  [[nodiscard]] std::expected<void, Error> Render(
      const contract::product::FrameParameters& /*frame*/,
      contract::pass::ImageTileCounter& /*passes*/,
      contract::film::HostFilm& /*film*/,
      contract::pass::BatchLog& /*batches*/) override {
    return {};
  }

  // The commits it ran.
  [[nodiscard]] int commits() const { return commits_; }
  // The thread its last commit ran on; a default id before any.
  [[nodiscard]] std::thread::id thread() const { return thread_; }

 private:
  // See name().
  std::string name_;
  // What each commit fails with; none to succeed.
  std::optional<Error> failure_;
  // See commits(). Only the device's own thread writes it. The test reads
  // it after OnEachDevice has joined the thread.
  int commits_ = 0;
  // See thread().
  std::thread::id thread_;
};

// Commits an empty change set on each of `devices`.
std::expected<void, Error> CommitOnEach(std::span<Device* const> devices) {
  const contract::prim::ChangeSet changes{};
  return OnEachDevice(
      devices, [&changes](Device& device) { return device.Commit(changes); });
}

// Each device runs the work once, on a thread of its own. Two devices that
// succeed each commit once, on two threads apart from the caller's.
TEST(OnEachDeviceTest, RunsTheWorkOnceOnEveryDeviceOnAThreadOfItsOwn) {
  RecordingDevice first("cpu0", std::nullopt);
  RecordingDevice second("gpu0", std::nullopt);
  const std::array<Device*, 2> devices{&first, &second};

  const std::expected<void, Error> done = CommitOnEach(devices);

  ASSERT_TRUE(done.has_value());
  EXPECT_EQ(first.commits(), 1);
  EXPECT_EQ(second.commits(), 1);
  EXPECT_NE(first.thread(), std::this_thread::get_id());
  EXPECT_NE(second.thread(), std::this_thread::get_id());
  EXPECT_NE(first.thread(), second.thread());
}

// The error is the first in the devices' order, not that of whichever
// thread finished first. Of three devices, the second and the third fail.
// The error is the second's, and every device still commits.
TEST(OnEachDeviceTest, FailsWithTheFirstErrorInTheirOrderNamingItsDevice) {
  RecordingDevice first("cpu0", std::nullopt);
  RecordingDevice second("gpu0", Error(ErrorCode::kNotFound, "no module"));
  RecordingDevice third("gpu1", Error(ErrorCode::kInternal, "broken"));
  const std::array<Device*, 3> devices{&first, &second, &third};

  const std::expected<void, Error> done = CommitOnEach(devices);

  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code(), ErrorCode::kNotFound);
  EXPECT_EQ(done.error().message(), "device gpu0: no module");
  // Every device ran, the failing ones too.
  EXPECT_EQ(first.commits(), 1);
  EXPECT_EQ(third.commits(), 1);
}

}  // namespace
}  // namespace umbra::device::pipeline
