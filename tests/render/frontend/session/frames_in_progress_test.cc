// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the frames in progress
// (src/render/frontend/session/frames_in_progress.h), the one owner of a frame
// from its sync to its finish. They check two promises.
//
// The host copies live just long enough. The host copies are what the prims of
// the scene convert themselves into at the sync. The devices read them as they
// commit the frame, and the next sync writes over them. So they must stay while
// any device has still to commit. Once every device has committed, nothing
// reads them, and the frame frees them itself.
//
// Two frames at most. The host syncs one frame ahead of the devices
// (docs/adr/0036-frames-render-one-after-another.md). So a third frame cannot
// begin while two are in progress, until the oldest has ended.
//
// Out of memory. A device that runs out of memory at a commit sits the frame
// out, and its warning says what filled its memory.
//
// The tests need no scene. The devices are up to two CPU devices, which commit
// an empty change set, or a GPU that runs out of memory at each commit. A
// vector, mapped memory, or a count stands for the host copies of every prim.
// The frames free it through the function they are given, so a test sees when
// they do.

#include "frames_in_progress.h"

#include <gtest/gtest.h>
#include <sys/mman.h>

#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

#include "diagnostics_capture.h"
#include "full_gpu.h"
#include "stage_render.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/metric/peak_rss.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/pipeline/device.h"

namespace umbra::render::frontend::session {
namespace {

// Memory that is in RAM from when the object is made until it is destroyed.
//
// The test of the RSS needs memory that leaves the RSS when it is freed. An
// allocator does not promise that: it may keep freed memory for later, as
// AddressSanitizer's does to catch a use after the free. So the object asks the
// kernel for its pages with mmap, and munmap gives them back at once.
//
// The kernel normally puts a page in RAM only once the process first uses it.
// MAP_POPULATE puts them all there from the start.
class ResidentMemory {
 public:
  explicit ResidentMemory(std::size_t bytes)
      : bytes_(bytes),
        mapping_(mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0)) {}

  ResidentMemory(const ResidentMemory&) = delete;
  ResidentMemory& operator=(const ResidentMemory&) = delete;
  ResidentMemory(ResidentMemory&&) = delete;
  ResidentMemory& operator=(ResidentMemory&&) = delete;

  ~ResidentMemory() {
    if (IsMapped()) {
      munmap(mapping_, bytes_);
    }
  }

  // Whether the kernel gave the memory.
  [[nodiscard]] bool IsMapped() const { return mapping_ != MAP_FAILED; }

 private:
  std::size_t bytes_;
  // Where the memory starts, or MAP_FAILED when the kernel refused it.
  void* mapping_;
};

// The host copies live until every device has committed the frame. With two
// devices, they outlive the first device's commit and go with the last.
TEST(FramesInProgressTest, HostCopiesLiveUntilEveryDeviceHasCommitted) {
  ASSERT_TRUE(StageRender::Initialize().has_value());
  device::cpu::CpuDevice cpu0(base::identity::NumaNode{0});
  device::cpu::CpuDevice cpu1(base::identity::NumaNode{0});
  const std::array<device::pipeline::Device*, 2> devices{&cpu0, &cpu1};
  // What the prims' host copies hold, until the frames free them.
  std::optional<std::vector<float>> host_copies(std::in_place, 3, 1.0F);
  FramesInProgress frames(devices, [&host_copies] { host_copies.reset(); });
  const auto frame = frames.Begin(base::quantity::TimeCode(1.0));
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  (*frame)->StartCommit(nullptr);
  (*frame)->Adopt({}, {}, std::make_shared<const contract::prim::ChangeSet>());

  ASSERT_TRUE((*frame)->Commit(cpu0).has_value());
  EXPECT_TRUE(host_copies.has_value());
  ASSERT_TRUE((*frame)->Commit(cpu1).has_value());
  EXPECT_FALSE(host_copies.has_value());
}

// A device that sits the frame out, having failed as it rendered an
// earlier frame, counts as committed, and as sitting out. cpu1 sits out:
// the host copies go once cpu0 commits, and the commit's statistics name
// cpu1 as sat out.
TEST(FramesInProgressTest, ADeviceThatSitsOutCountsAsCommittedAndSatOut) {
  ASSERT_TRUE(StageRender::Initialize().has_value());
  device::cpu::CpuDevice cpu0(base::identity::NumaNode{0});
  device::cpu::CpuDevice cpu1(base::identity::NumaNode{0});
  const std::array<device::pipeline::Device*, 2> devices{&cpu0, &cpu1};
  std::optional<std::vector<float>> host_copies(std::in_place, 3, 1.0F);
  FramesInProgress frames(devices, [&host_copies] { host_copies.reset(); });
  const auto frame = frames.Begin(base::quantity::TimeCode(1.0));
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  (*frame)->StartCommit(nullptr);
  (*frame)->Adopt({}, {}, std::make_shared<const contract::prim::ChangeSet>());

  (*frame)->SitsOut(cpu1);
  EXPECT_TRUE(host_copies.has_value());
  ASSERT_TRUE((*frame)->Commit(cpu0).has_value());
  EXPECT_FALSE(host_copies.has_value());

  const contract::metric::CommitStatistics statistics =
      (*frame)->ReadCommitStatistics();
  ASSERT_EQ(statistics.by_device.size(), 2U);
  EXPECT_EQ(statistics.by_device.at(0).fit, contract::metric::CommitFit::kFits);
  EXPECT_EQ(statistics.by_device.at(1).fit,
            contract::metric::CommitFit::kSatOut);
}

// A device that runs out of memory at a commit warns of what filled it: the
// bytes it held of its capacity, and its largest kinds, largest first. The
// cameras, the fourth kind, and the kinds that hold nothing are left out. The
// device counts as committed, and as sat out.
TEST(FramesInProgressTest, ADeviceOutOfMemoryWarnsOfWhatFilledIt) {
  const base::diagnostic::testing::LogCapture log;
  const std::unique_ptr<device::pipeline::Device> gpu0 = testing::MakeFullGpu();
  const std::array<device::pipeline::Device*, 1> devices{gpu0.get()};
  FramesInProgress frames(devices, [] {});
  const auto frame = frames.Begin(base::quantity::TimeCode(1.0));
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  (*frame)->StartCommit(nullptr);
  (*frame)->Adopt({}, {}, std::make_shared<const contract::prim::ChangeSet>());

  const auto committed = (*frame)->Commit(*gpu0);

  ASSERT_FALSE(committed.has_value());
  EXPECT_EQ(log.TextAt(base::diagnostic::LogLevel::kWarning),
            "gpu0 ran out of memory: cudaMalloc failed; it held 13.5 MiB of "
            "its 16 MiB: textures 9 MiB, structures 3 MiB, points 1 MiB; it "
            "sits out the rest of the run\n");
  const contract::metric::CommitStatistics statistics =
      (*frame)->ReadCommitStatistics();
  ASSERT_EQ(statistics.by_device.size(), 1U);
  EXPECT_EQ(statistics.by_device.at(0).fit,
            contract::metric::CommitFit::kSatOut);
  EXPECT_EQ(statistics.by_device.at(0).figures.held_bytes,
            gpu0->last_commit().held_bytes);
}

// The commit reads the process's RSS, the memory it has in RAM, once every
// device has committed, while the host copies are still held. Host copies of
// 64 MiB are then in the RSS. The RSS read once they are freed is lower by
// about as much. The test asks for half of that, 32 MiB, since the rest of the
// process also takes and gives back memory.
TEST(FramesInProgressTest, ReadsTheRssWhileTheHostCopiesAreHeld) {
  ASSERT_TRUE(StageRender::Initialize().has_value());
  device::cpu::CpuDevice cpu0(base::identity::NumaNode{0});
  const std::array<device::pipeline::Device*, 1> devices{&cpu0};
  constexpr std::size_t kHostCopyBytes = std::size_t{64} << 20U;
  std::optional<ResidentMemory> host_copies(std::in_place, kHostCopyBytes);
  ASSERT_TRUE(host_copies->IsMapped());
  FramesInProgress frames(devices, [&host_copies] { host_copies.reset(); });
  const auto frame = frames.Begin(base::quantity::TimeCode(1.0));
  ASSERT_TRUE(frame.has_value()) << frame.error().message();
  (*frame)->StartCommit(nullptr);
  (*frame)->Adopt({}, {}, std::make_shared<const contract::prim::ChangeSet>());

  ASSERT_TRUE((*frame)->Commit(cpu0).has_value());
  ASSERT_FALSE(host_copies.has_value());
  const base::quantity::Bytes committed =
      (*frame)->ReadCommitStatistics().rss_bytes;
  EXPECT_GE(committed, contract::metric::RssBytes() +
                           base::quantity::Bytes(kHostCopyBytes / 2));
}

// A frame that no device commits frees its host copies as the next frame
// begins, before that frame's sync would rewrite them. The case is a frame
// never handed to the devices, as when an earlier render failed.
TEST(FramesInProgressTest, AFrameNoDeviceCommitsFreesItsHostCopiesAtTheNext) {
  int freed = 0;
  FramesInProgress frames({}, [&freed] { ++freed; });

  ASSERT_TRUE(frames.Begin(base::quantity::TimeCode(1.0)).has_value());
  EXPECT_EQ(freed, 0);
  ASSERT_TRUE(frames.Begin(base::quantity::TimeCode(2.0)).has_value());
  EXPECT_EQ(freed, 1);
}

// At most two frames are in progress. Two frames refuse a third, even once
// the oldest is finished, until the oldest has ended.
TEST(FramesInProgressTest, AThirdFrameWaitsUntilTheOldestHasEnded) {
  FramesInProgress frames({}, [] {});
  ASSERT_TRUE(frames.Begin(base::quantity::TimeCode(1.0)).has_value());
  ASSERT_TRUE(frames.Begin(base::quantity::TimeCode(2.0)).has_value());

  const auto third = frames.Begin(base::quantity::TimeCode(3.0));
  ASSERT_FALSE(third.has_value());
  EXPECT_EQ(third.error().code(), base::core::ErrorCode::kInternal);

  // Frame 1 is finished, but it is still in progress until it has ended.
  FrameInProgress* const oldest = frames.FinishNext();
  ASSERT_NE(oldest, nullptr);
  EXPECT_EQ(oldest->statistics().time_code, base::quantity::TimeCode(1.0));
  EXPECT_FALSE(frames.Begin(base::quantity::TimeCode(3.0)).has_value());
  frames.End();
  EXPECT_TRUE(frames.Begin(base::quantity::TimeCode(3.0)).has_value());
}

}  // namespace
}  // namespace umbra::render::frontend::session
