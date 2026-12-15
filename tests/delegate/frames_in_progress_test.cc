// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the frames in progress (src/delegate/frames_in_progress.h), the
// one owner of a frame from its sync to its finish. A frame's change set
// views the host copies its sync wrote (src/delegate/hydra.h), so they must
// live while any device has still to commit it, and the next sync must not
// rewrite them before then; once every device has, nothing reads them, and
// the frame frees them itself, with no caller to remember it. And since
// the host syncs at most one frame ahead of the devices
// (docs/adr/0036-frames-render-one-after-another.md), a third frame cannot
// begin while two are in progress, until the oldest has ended.
//
// The devices are two CPU devices, which commit an empty change set; the
// host copies stand for those of every prim, which the frames free through
// the function they are given.

#include "frames_in_progress.h"

#include <gtest/gtest.h>

#include <array>
#include <memory>
#include <optional>
#include <vector>

#include "stage_render.h"
#include "umbra/core/error.h"
#include "umbra/device/change_set.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/device.h"

namespace umbra::delegate::internal {
namespace {

// The host copies outlive the first device's commit, and go with the last.
TEST(FramesInProgressTest, HostCopiesLiveUntilEveryDeviceHasCommitted) {
  ASSERT_TRUE(StageRender::Initialize().has_value());
  device::cpu::CpuDevice cpu0(0);
  device::cpu::CpuDevice cpu1(0);
  const std::array<device::Device*, 2> devices{&cpu0, &cpu1};
  // What the prims' host copies hold, until the frames free them.
  std::optional<std::vector<float>> host_copies(std::in_place, 3, 1.0F);
  FramesInProgress frames(devices, [&host_copies] { host_copies.reset(); });
  const auto frame = frames.Begin(1.0);
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  (*frame)->StartCommit(nullptr);
  (*frame)->Adopt({}, {}, std::make_shared<const device::ChangeSet>());

  ASSERT_TRUE((*frame)->Commit(cpu0).has_value());
  EXPECT_TRUE(host_copies.has_value());
  ASSERT_TRUE((*frame)->Commit(cpu1).has_value());
  EXPECT_FALSE(host_copies.has_value());
}

// A frame never handed to the devices, as when its render failed before,
// has no device to commit it: its host copies are freed as the next
// frame begins, before that frame's sync would rewrite them.
TEST(FramesInProgressTest, AFrameNoDeviceCommitsFreesItsHostCopiesAtTheNext) {
  int freed = 0;
  FramesInProgress frames({}, [&freed] { ++freed; });

  ASSERT_TRUE(frames.Begin(1.0).has_value());
  EXPECT_EQ(freed, 0);
  ASSERT_TRUE(frames.Begin(2.0).has_value());
  EXPECT_EQ(freed, 1);
}

// Two frames in progress refuse a third, even once the oldest is finished,
// until it has ended.
TEST(FramesInProgressTest, AThirdFrameWaitsUntilTheOldestHasEnded) {
  FramesInProgress frames({}, [] {});
  ASSERT_TRUE(frames.Begin(1.0).has_value());
  ASSERT_TRUE(frames.Begin(2.0).has_value());

  const auto third = frames.Begin(3.0);
  ASSERT_FALSE(third.has_value());
  EXPECT_EQ(third.error().code(), core::ErrorCode::kInternal);

  // Finished, frame 1 is still in progress until it has ended.
  FrameInProgress* const oldest = frames.FinishNext();
  ASSERT_NE(oldest, nullptr);
  EXPECT_EQ(oldest->statistics().time_code, 1.0);
  EXPECT_FALSE(frames.Begin(3.0).has_value());
  frames.End();
  EXPECT_TRUE(frames.Begin(3.0).has_value());
}

}  // namespace
}  // namespace umbra::delegate::internal
