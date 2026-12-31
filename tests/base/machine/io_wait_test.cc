// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the IO figures of a phase (include/umbra/base/machine/io_wait.h).
// The tests check that:
// - the time a phase was blocked is the larger of its PSI time and the
//   sampled time of the resource its file is on, and that only a file on a
//   FUSE mount has a sampled time;
// - a time without a source leaves the other to stand alone, and two
//   times without one give none;
// - on the machine's own /proc, a meter's sampled times have a source, and
//   are 0 for a phase that waits on no FUSE mount;
// - the process's wait sampler runs its thread while a meter lives, and
//   stops it with the meter.

#include "umbra/base/machine/io_wait.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>
#include <thread>

#include "umbra/base/machine/file_system.h"

namespace umbra::base::machine {
namespace {

using Seconds = std::chrono::duration<double>;

// The file systems a phase's file may be on.
const FileSystem kVirtiofs{.kind = FileSystemKind::kOtherMount,
                           .type = "virtiofs"};
const FileSystem kSshfs{.kind = FileSystemKind::kNetworkMount,
                        .type = "fuse.sshfs"};
const FileSystem kNfs{.kind = FileSystemKind::kNetworkMount, .type = "nfs"};
const FileSystem kLocalDisk{.kind = FileSystemKind::kLocalDisk, .type = "xfs"};
const FileSystem kUnknownFuse{.kind = FileSystemKind::kOtherMount,
                              .type = "fuse.unknown"};

// The figures of a phase that PSI saw blocked 1 s, while the sampler
// caught 4 s on the disk and 3 s on the network.
IoFigures Figures() {
  IoFigures figures;
  figures.blocked = Seconds(1.0);
  figures.sampled_disk_blocked = Seconds(4.0);
  figures.sampled_network_blocked = Seconds(3.0);
  return figures;
}

// A wait on virtiofs counts toward the disk. So a phase whose file is there
// takes the disk's sampled time, 4 s, which is more than PSI's 1 s.
TEST(BlockedOn, TakesTheSampledDiskTimeForAFileOnVirtiofs) {
  EXPECT_EQ(BlockedOn(Figures(), kVirtiofs), Seconds(4.0));
}

// A wait on a FUSE network mount counts toward the network. So the phase takes
// the network's sampled time, 3 s, and not the disk's.
TEST(BlockedOn, TakesTheSampledNetworkTimeForAFileOnAFuseNetworkMount) {
  EXPECT_EQ(BlockedOn(Figures(), kSshfs), Seconds(3.0));
}

// PSI counts the waits of a local disk, and NFS has counters of its own.
// What an unknown FUSE waits on is unknown. Their phases keep the PSI time.
TEST(BlockedOn, KeepsThePsiTimeForAFileOnAnyOtherFileSystem) {
  EXPECT_EQ(BlockedOn(Figures(), kLocalDisk), Seconds(1.0));
  EXPECT_EQ(BlockedOn(Figures(), kNfs), Seconds(1.0));
  EXPECT_EQ(BlockedOn(Figures(), kUnknownFuse), Seconds(1.0));
}

// A buffered read on virtiofs may show more in PSI than in the samples.
TEST(BlockedOn, KeepsThePsiTimeWhenItIsTheLarger) {
  IoFigures figures = Figures();
  figures.blocked = Seconds(5.0);
  EXPECT_EQ(BlockedOn(figures, kVirtiofs), Seconds(5.0));
}

// A time without a source leaves the other one. The cases are a system with no
// PSI, on virtiofs and on a local disk, where no time is left, and one where
// the sampler has no source.
TEST(BlockedOn, TakesTheTimeThatHasASource) {
  IoFigures without_psi = Figures();
  without_psi.blocked = std::nullopt;
  EXPECT_EQ(BlockedOn(without_psi, kVirtiofs), Seconds(4.0));
  EXPECT_EQ(BlockedOn(without_psi, kLocalDisk), std::nullopt);
  IoFigures without_samples = Figures();
  without_samples.sampled_disk_blocked = std::nullopt;
  EXPECT_EQ(BlockedOn(without_samples, kVirtiofs), Seconds(1.0));
}

// What a test waits to see of the wait sampler's thread.
enum class WantedThread : std::uint8_t { kRunning, kGone };

// Returns whether a thread of this process is named "wait sampler", by
// the threads' /proc/self/task/<tid>/comm. A thread names itself as it
// starts, so the function waits up to 10 s for `wanted`.
bool HasWaitSamplerThread(WantedThread wanted) {
  const std::chrono::steady_clock::time_point deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  for (;;) {
    bool found = false;
    std::error_code error;
    for (std::filesystem::directory_iterator entry("/proc/self/task", error),
         end;
         !error && entry != end; entry.increment(error)) {
      std::string comm;
      std::getline(std::ifstream(entry->path() / "comm"), comm);
      found = found || comm == "wait sampler";
    }
    if (found == (wanted == WantedThread::kRunning) ||
        std::chrono::steady_clock::now() >= deadline) {
      return found;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

// Linux shows a process its own threads' system calls, so the sampler has
// a source. A meter that measures nothing has caught no wait.
TEST(IoMeter, HasSampledTimesOfZeroForAPhaseWithNoWait) {
  const IoMeter meter;
  const IoFigures figures = meter.Read();
  EXPECT_EQ(figures.sampled_disk_blocked, Seconds(0.0));
  EXPECT_EQ(figures.sampled_network_blocked, Seconds(0.0));
}

// A phase is sampled for as long as its meter lives. The sampler's thread
// runs under the meter, and is gone once the meter is: the sampler stops
// with the phase.
TEST(IoMeter, HasTheWaitSamplerSampleWhileItLives) {
  EXPECT_FALSE(HasWaitSamplerThread(WantedThread::kGone));
  {
    const IoMeter meter;
    EXPECT_TRUE(HasWaitSamplerThread(WantedThread::kRunning));
  }
  EXPECT_FALSE(HasWaitSamplerThread(WantedThread::kGone));
}

}  // namespace
}  // namespace umbra::base::machine
