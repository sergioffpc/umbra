// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the hints of include/umbra/contract/metric/hints.h, through its
// public functions. Each test writes the figures of a frame, a machine or a
// connection by hand, and checks the hints that they fire.
//
// A hint sends its user to change a setting. So a rule is right when two things
// hold:
// - it fires when its figures agree on the cause. The tests then compare its
//   finding and its remedy in full, because the user acts on those words;
// - it stays quiet when only one figure points at the cause, or when the phase
//   is too short to matter. A healthy frame fires no hint.

#include "umbra/contract/metric/hints.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/identity/network.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/base/machine/file_system.h"
#include "umbra/base/machine/io_wait.h"
#include "umbra/base/machine/system_figures.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/frame_statistics.h"

namespace umbra::contract::metric {
namespace {

using std::chrono::duration;

using base::quantity::kGiB;
using base::quantity::kKiB;
using base::quantity::kMiB;

// The size umbra wants for a connection's buffers.
constexpr base::quantity::Bytes kWanted(6'250'000);

// Returns a frame of 40 s with one product, beauty.exr, written in 100 ms.
// The frame is healthy, as long as its system is.
FrameStatistics HealthyFrame() {
  FrameStatistics frame;
  frame.time = duration<double>(40.0);
  frame.peak_rss_bytes = 4U * kGiB;
  ProductStatistics product;
  product.file = "beauty.exr";
  product.render.time = duration<double>(38.0);
  product.write.time = duration<double>(0.1);
  product.write.io.blocked = duration<double>(0.01);
  product.write.io.written_bytes = 33U * kMiB;
  frame.products.push_back(product);
  return frame;
}

// Returns the connection to render02 over 40 s of its devices' render. The
// connection is healthy: its buffers may grow to what umbra wants, and
// almost no segment was sent again.
NodeLink HealthyLink() {
  return {
      .render_node = base::identity::HostName("render02"),
      .rendering = duration<double>(40.0),
      .film_wait = duration<double>(0.5),
      .received_bytes = base::quantity::Bytes(905'969'664),
      .segments_sent = base::quantity::SegmentCount(128'402),
      .segments_retransmitted = base::quantity::SegmentCount(2),
      .buffer_wanted = kWanted,
      .buffer_ceiling = kWanted,
  };
}

// Returns a load of the stage that took `time`, none of it blocked on IO.
LoadStatistics LoadOf(duration<double> time) {
  LoadStatistics load;
  load.time = time;
  load.io.blocked = duration<double>(0.0);
  return load;
}

// Returns a context with no limit and local files. It holds no load, as
// for a frame after the first.
HintContext HealthyContext() {
  HintContext context;
  context.system.major_faults = base::machine::MajorFaultCount(12);
  context.system.cpus = base::machine::CpuCount(32);
  context.product_file_systems = {base::machine::FileSystem{}};
  return context;
}

// A healthy machine fires no hint. A frame, a load and a link, all
// healthy, fire none.
TEST(HintsTest, AHealthyFrameFiresNone) {
  FrameStatistics frame = HealthyFrame();
  frame.commit.time = duration<double>(4.0);
  HintContext context = HealthyContext();
  context.load = LoadOf(duration<double>(0.4));
  EXPECT_TRUE(HintsOf(frame, context).empty());
  EXPECT_TRUE(LinkHintsOf(HealthyLink()).empty());
}

// memory-limit fires when the limit was reached and pages were read back.
// The case reaches a 16 GiB limit 37 times, with 18,400 major faults.
TEST(HintsTest, AMemoryLimitReachedWithMajorFaultsFires) {
  FrameStatistics frame = HealthyFrame();
  frame.peak_rss_bytes = base::quantity::Bytes(16'965'120'819);  // 15.8 GiB.
  HintContext context = HealthyContext();
  context.system.major_faults = base::machine::MajorFaultCount(18'400);
  context.system.memory_limit = 16U * kGiB;
  context.system.memory_limit_reached = base::machine::MemoryLimitHitCount(37);
  const std::vector<Hint> hints = HintsOf(frame, context);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "memory-limit");
  EXPECT_EQ(hints.at(0).finding,
            "18,400 major page faults in the frame; the container's memory "
            "limit, 16 GiB, was reached 37 times, against a peak RSS of "
            "15.8 GiB.");
  // 1.5 times the limit, the larger of the two, is 24 GiB.
  EXPECT_EQ(hints.at(0).remedy,
            "Raise the container's memory limit half again above the larger "
            "of the two:\npodman run --memory=24g ...");
}

// memory-limit stays quiet without major faults. Reaching the limit
// without reading pages back held the render back in nothing a hint can
// show. The case has 500 major faults.
TEST(HintsTest, AMemoryLimitReachedWithFewMajorFaultsIsQuiet) {
  HintContext context = HealthyContext();
  context.system.major_faults = base::machine::MajorFaultCount(500);
  context.system.memory_limit = 16U * kGiB;
  context.system.memory_limit_reached = base::machine::MemoryLimitHitCount(37);
  EXPECT_TRUE(HintsOf(HealthyFrame(), context).empty());
}

// Returns the periods of a CPU quota over a frame of 40 s: 400 periods of
// 100 ms, of which the quota stopped umbra in `throttled`.
base::machine::QuotaPeriods PeriodsOfAFrame(std::uint64_t throttled) {
  return {.passed = base::machine::QuotaPeriodCount(400),
          .throttled = base::machine::QuotaPeriodCount(throttled)};
}

// cpu-limit fires when a limit below the CPUs throttled the frame. The
// case limits 32 CPUs to 4, and stops umbra in 120 of the frame's 400
// periods. The kernel adds up the throttled time over the CPUs, so it is
// 300 s, longer than the frame's 40 s. The finding does not read it.
TEST(HintsTest, ACpuLimitThatThrottledTheFrameFires) {
  HintContext context = HealthyContext();
  context.system.cpu_limit = 4.0;
  context.system.throttled = duration<double>(300.0);
  context.system.quota_periods = PeriodsOfAFrame(120);
  const std::vector<Hint> hints = HintsOf(HealthyFrame(), context);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "cpu-limit");
  EXPECT_EQ(hints.at(0).finding,
            "the container's CPU limit, 4 CPUs, stopped umbra in 120 of the "
            "frame's 400 quota periods (30%); its threads may run on 32 "
            "CPUs.");
  EXPECT_EQ(hints.at(0).remedy,
            "Give the container the CPUs umbra runs on:\npodman run "
            "--cpus=32 ...");
}

// cpu-limit fires from a tenth of the frame's periods on. The kernel's
// throttled time is the same 60 s in every case, longer than the frame's 40 s,
// and decides nothing: 40 periods of 400 fire, and 39 do not. Without the
// periods the rule stays quiet.
TEST(HintsTest, ACpuLimitFiresFromATenthOfThePeriods) {
  HintContext context = HealthyContext();
  context.system.cpu_limit = 4.0;
  context.system.throttled = duration<double>(60.0);
  context.system.quota_periods = PeriodsOfAFrame(40);
  EXPECT_EQ(HintsOf(HealthyFrame(), context).size(), 1U);
  context.system.quota_periods = PeriodsOfAFrame(39);
  EXPECT_TRUE(HintsOf(HealthyFrame(), context).empty());
  context.system.quota_periods = std::nullopt;
  EXPECT_TRUE(HintsOf(HealthyFrame(), context).empty());
}

// cpu-limit stays quiet when the limit is every CPU umbra may run on. Such
// a limit throttles only work that no CPU was free for, so raising it
// changes nothing. The case limits 32 CPUs to 32.
TEST(HintsTest, ACpuLimitOfEveryCpuIsQuiet) {
  HintContext context = HealthyContext();
  context.system.cpu_limit = 32.0;
  context.system.quota_periods = PeriodsOfAFrame(120);
  EXPECT_TRUE(HintsOf(HealthyFrame(), context).empty());
}

// cpu-pressure fires when umbra's threads waited for CPUs it left unused:
// other processes took them. The case waits 6 s of the frame's 40 s, while
// umbra used 640 s of CPU time, 16 of its 32 CPUs.
TEST(HintsTest, CpuPressureWithCpusLeftUnusedFires) {
  HintContext context = HealthyContext();
  context.system.cpu_pressure = duration<double>(6.0);
  context.system.cpu_usage = duration<double>(640.0);
  const std::vector<Hint> hints = HintsOf(HealthyFrame(), context);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "cpu-pressure");
  EXPECT_EQ(hints.at(0).finding,
            "umbra's threads waited for a CPU 6.00 s of the frame's 40.00 s "
            "(15%), while umbra used 16.0 of the 32 CPUs it may run on: "
            "other processes took the rest.");
  EXPECT_EQ(hints.at(0).remedy,
            "Find the processes that take the CPUs, or render with umbra "
            "alone on the machine:\ntop -o %CPU");
}

// cpu-pressure stays quiet when umbra kept its CPUs busy. Its own threads
// then outnumber the CPUs, and no other process is to blame. The case uses
// 1,248 s of CPU time over 40 s, 31.2 of 32 CPUs.
TEST(HintsTest, CpuPressureWithEveryCpuBusyIsQuiet) {
  HintContext context = HealthyContext();
  context.system.cpu_pressure = duration<double>(6.0);
  context.system.cpu_usage = duration<double>(1248.0);
  EXPECT_TRUE(HintsOf(HealthyFrame(), context).empty());
}

// cpu-pressure stays quiet when cpu-limit fires: the limit explains the
// wait. Without the CPU time umbra used, it is quiet too.
TEST(HintsTest, CpuPressureUnderACpuLimitOrWithoutUsageIsQuiet) {
  HintContext limited = HealthyContext();
  limited.system.cpu_limit = 4.0;
  limited.system.quota_periods = PeriodsOfAFrame(120);
  limited.system.cpu_pressure = duration<double>(12.0);
  limited.system.cpu_usage = duration<double>(100.0);
  const std::vector<Hint> hints = HintsOf(HealthyFrame(), limited);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "cpu-limit");
  HintContext unknown = HealthyContext();
  unknown.system.cpu_pressure = duration<double>(6.0);
  EXPECT_TRUE(HintsOf(HealthyFrame(), unknown).empty());
}

// memory-stall fires when umbra waited for memory and read pages back,
// below any memory limit: the machine's memory is short. The case waits
// 8 s of 40 s, with 18,400 major faults and no limit.
TEST(HintsTest, AMemoryStallWithMajorFaultsBelowTheLimitFires) {
  HintContext context = HealthyContext();
  context.system.memory_stalled = duration<double>(8.0);
  context.system.major_faults = base::machine::MajorFaultCount(18'400);
  const std::vector<Hint> hints = HintsOf(HealthyFrame(), context);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "memory-stall");
  EXPECT_EQ(hints.at(0).finding,
            "18,400 major page faults in the frame, and umbra waited for "
            "memory 8.00 s of the frame's 40.00 s (20%), with no memory "
            "limit reached: the machine's memory is short.");
  EXPECT_EQ(hints.at(0).remedy,
            "Find the processes that hold the memory, and whether the "
            "machine swaps (columns si and so):\nps -eo rss,comm "
            "--sort=-rss\nvmstat 1");
}

// memory-stall stays quiet when the memory limit was reached, since
// memory-limit fires instead. It stays quiet with few major faults too.
TEST(HintsTest, AMemoryStallAtTheLimitOrWithFewFaultsIsQuiet) {
  HintContext limited = HealthyContext();
  limited.system.memory_stalled = duration<double>(8.0);
  limited.system.major_faults = base::machine::MajorFaultCount(18'400);
  limited.system.memory_limit = 16U * kGiB;
  limited.system.memory_limit_reached = base::machine::MemoryLimitHitCount(37);
  const std::vector<Hint> hints = HintsOf(HealthyFrame(), limited);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "memory-limit");
  HintContext few = HealthyContext();
  few.system.memory_stalled = duration<double>(8.0);
  few.system.major_faults = base::machine::MajorFaultCount(500);
  EXPECT_TRUE(HintsOf(HealthyFrame(), few).empty());
}

// checkpoint-io fires as write-io does, for a checkpoint written. The case
// blocks 3 s of a 4 s checkpoint, on NFS. Of the frame's checkpoints, one
// fires.
TEST(HintsTest, ACheckpointBlockedOnANetworkMountFires) {
  CheckpointWriteStatistics checkpoint;
  checkpoint.time = duration<double>(4.0);
  checkpoint.bytes = 512U * kMiB;
  checkpoint.io.blocked = duration<double>(3.0);
  HintContext context = HealthyContext();
  context.checkpoints = {checkpoint, checkpoint};
  context.checkpoint_file_system = {
      .kind = base::machine::FileSystemKind::kNetworkMount, .type = "nfs"};
  const std::vector<Hint> hints = HintsOf(HealthyFrame(), context);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "checkpoint-io");
  EXPECT_EQ(hints.at(0).finding,
            "writing the checkpoint was blocked on IO 3.00 s of its 4.00 s "
            "(75%); its file is on a network mount (nfs).");
  EXPECT_EQ(hints.at(0).remedy,
            "Write the run to a local disk, or measure the mount's write "
            "throughput against the link's:\ndd if=/dev/zero "
            "of=<directory>/umbra-test bs=1M count=1024 oflag=direct\n"
            "ethtool <interface> | grep Speed");
}

// checkpoint-io fires on an other mount on the blocked share alone, as
// write-io does. The case blocks 3 s of a 4 s checkpoint on virtiofs.
TEST(HintsTest, ACheckpointBlockedOnAnOtherMountFires) {
  CheckpointWriteStatistics checkpoint;
  checkpoint.time = duration<double>(4.0);
  checkpoint.io.blocked = duration<double>(3.0);
  HintContext context = HealthyContext();
  context.checkpoints = {checkpoint};
  context.checkpoint_file_system = {
      .kind = base::machine::FileSystemKind::kOtherMount, .type = "virtiofs"};
  const std::vector<Hint> hints = HintsOf(HealthyFrame(), context);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "checkpoint-io");
  EXPECT_EQ(hints.at(0).finding,
            "writing the checkpoint was blocked on IO 3.00 s of its 4.00 s "
            "(75%); its file is on a virtiofs mount.");
  EXPECT_EQ(hints.at(0).remedy,
            "Write the run to a local disk, or measure the mount's write "
            "throughput:\ndd if=/dev/zero of=<directory>/umbra-test bs=1M "
            "count=1024 oflag=direct");
}

// checkpoint-io stays quiet for a checkpoint on a local disk that umbra
// wrote nothing to, as write-io does.
TEST(HintsTest, ACheckpointBlockedWithoutItsOwnIoIsQuiet) {
  CheckpointWriteStatistics checkpoint;
  checkpoint.time = duration<double>(4.0);
  checkpoint.io.blocked = duration<double>(3.0);
  HintContext context = HealthyContext();
  context.checkpoints = {checkpoint};
  EXPECT_TRUE(HintsOf(HealthyFrame(), context).empty());
}

// load-io fires when the load blocked on IO and the scene is on a network
// mount. The case blocks 2.1 s of a 3 s load, on NFS.
TEST(HintsTest, ALoadBlockedOnANetworkMountFires) {
  HintContext context = HealthyContext();
  context.load = LoadOf(duration<double>(3.0));
  context.load->io.blocked = duration<double>(2.1);
  context.scene_file_system = {
      .kind = base::machine::FileSystemKind::kNetworkMount, .type = "nfs"};
  const std::vector<Hint> hints = HintsOf(HealthyFrame(), context);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "load-io");
  EXPECT_EQ(hints.at(0).finding,
            "loading the stage was blocked on IO 2.10 s of its 3.00 s (70%); "
            "its file is on a network mount (nfs).");
  EXPECT_EQ(hints.at(0).remedy,
            "Render from a copy of the scene on a local disk, or measure the "
            "mount's read throughput against the link's:\ndd if=<file> "
            "of=/dev/null bs=1M\nethtool <interface> | grep Speed");
}

// load-io fires on the blocked share alone when the scene is on an other
// mount, whose bytes no counter holds. The case blocks 2.1 s of a 3 s load
// on virtiofs, with no byte read from a disk.
TEST(HintsTest, ALoadBlockedOnAnOtherMountFires) {
  HintContext context = HealthyContext();
  context.load = LoadOf(duration<double>(3.0));
  context.load->io.blocked = duration<double>(2.1);
  context.scene_file_system = {
      .kind = base::machine::FileSystemKind::kOtherMount, .type = "virtiofs"};
  const std::vector<Hint> hints = HintsOf(HealthyFrame(), context);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "load-io");
  EXPECT_EQ(hints.at(0).finding,
            "loading the stage was blocked on IO 2.10 s of its 3.00 s (70%); "
            "its file is on a virtiofs mount.");
  EXPECT_EQ(hints.at(0).remedy,
            "Render from a copy of the scene on a local disk, or measure the "
            "mount's read throughput:\ndd if=<file> of=/dev/null bs=1M");
}

// write-io fires on an other mount as on a network mount, with no byte
// written to a disk. The case blocks 1.5 s of a 2 s write on a FUSE mount.
TEST(HintsTest, AWriteBlockedOnAnOtherMountFires) {
  FrameStatistics frame = HealthyFrame();
  frame.products.at(0).write.time = duration<double>(2.0);
  frame.products.at(0).write.io.blocked = duration<double>(1.5);
  frame.products.at(0).write.io.written_bytes = base::quantity::Bytes();
  HintContext context = HealthyContext();
  context.product_file_systems = {
      {.kind = base::machine::FileSystemKind::kOtherMount,
       .type = "fuse.unknown"}};
  const std::vector<Hint> hints = HintsOf(frame, context);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "write-io");
  EXPECT_EQ(hints.at(0).finding,
            "writing beauty.exr was blocked on IO 1.50 s of its 2.00 s (75%); "
            "its file is on a fuse.unknown mount.");
  EXPECT_EQ(hints.at(0).remedy,
            "Write the run to a local disk, or measure the mount's write "
            "throughput:\ndd if=/dev/zero of=<directory>/umbra-test bs=1M "
            "count=1024 oflag=direct");
}

// write-io fires when a write blocked on IO while umbra wrote to the
// disk. The case blocks 1.5 s of a 2 s write of 33 MiB.
TEST(HintsTest, AWriteBlockedOnTheDiskItWroteToFires) {
  FrameStatistics frame = HealthyFrame();
  frame.products.at(0).write.time = duration<double>(2.0);
  frame.products.at(0).write.io.blocked = duration<double>(1.5);
  const std::vector<Hint> hints = HintsOf(frame, HealthyContext());
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "write-io");
  EXPECT_EQ(hints.at(0).finding,
            "writing beauty.exr was blocked on IO 1.50 s of its 2.00 s (75%), "
            "while umbra wrote 33 MiB.");
  EXPECT_EQ(hints.at(0).remedy,
            "Measure the disk while umbra renders:\niostat -x 1\nA %util "
            "near 100 with an w_await above a few ms means the disk is the "
            "limit: write the run to a faster disk.");
}

// Returns the value of the figure `name` that `hint` read, or none when the
// hint read no such figure.
std::optional<double> FigureOf(const Hint& hint, std::string_view name) {
  for (const HintFigure& figure : hint.figures) {
    if (figure.name == name) {
      return figure.value;
    }
  }
  return std::nullopt;
}

// load-io reads the larger of the PSI time and the sampled time of the
// resource the scene is on. PSI misses the waits on a virtiofs mount. The
// case blocks 0.1 s of a 3 s load by PSI, and 2.1 s by the samples of the
// disk. The hint names both figures.
TEST(HintsTest, ALoadWhoseSampledDiskWaitPassesTheThresholdFires) {
  HintContext context = HealthyContext();
  context.load = LoadOf(duration<double>(3.0));
  context.load->io.blocked = duration<double>(0.1);
  context.load->io.sampled_disk_blocked = duration<double>(2.1);
  context.load->io.sampled_network_blocked = duration<double>(0.0);
  context.scene_file_system = {
      .kind = base::machine::FileSystemKind::kOtherMount, .type = "virtiofs"};
  const std::vector<Hint> hints = HintsOf(HealthyFrame(), context);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "load-io");
  EXPECT_EQ(hints.at(0).finding,
            "loading the stage was blocked on IO 2.10 s of its 3.00 s (70%); "
            "its file is on a virtiofs mount.");
  EXPECT_EQ(FigureOf(hints.at(0), "blocked_seconds"), 0.1);
  EXPECT_EQ(FigureOf(hints.at(0), "sampled_disk_blocked_seconds"), 2.1);
  EXPECT_EQ(FigureOf(hints.at(0), "sampled_network_blocked_seconds"),
            std::nullopt);
}

// write-io reads the sampled time as load-io does. The case blocks 0.05 s
// of a 2 s write by PSI, and 1.5 s by the samples of the disk, on virtiofs.
TEST(HintsTest, AWriteWhoseSampledDiskWaitPassesTheThresholdFires) {
  FrameStatistics frame = HealthyFrame();
  frame.products.at(0).write.time = duration<double>(2.0);
  frame.products.at(0).write.io.blocked = duration<double>(0.05);
  frame.products.at(0).write.io.sampled_disk_blocked = duration<double>(1.5);
  frame.products.at(0).write.io.written_bytes = base::quantity::Bytes(0);
  HintContext context = HealthyContext();
  context.product_file_systems = {
      {.kind = base::machine::FileSystemKind::kOtherMount, .type = "virtiofs"}};
  const std::vector<Hint> hints = HintsOf(frame, context);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "write-io");
  EXPECT_EQ(hints.at(0).finding,
            "writing beauty.exr was blocked on IO 1.50 s of its 2.00 s (75%); "
            "its file is on a virtiofs mount.");
  EXPECT_EQ(FigureOf(hints.at(0), "sampled_disk_blocked_seconds"), 1.5);
}

// checkpoint-io reads the sampled time too. The case blocks nothing of a
// 4 s checkpoint by PSI, and 3 s by the samples of the disk, on virtiofs.
TEST(HintsTest, ACheckpointWhoseSampledDiskWaitPassesTheThresholdFires) {
  CheckpointWriteStatistics checkpoint;
  checkpoint.time = duration<double>(4.0);
  checkpoint.io.blocked = duration<double>(0.0);
  checkpoint.io.sampled_disk_blocked = duration<double>(3.0);
  HintContext context = HealthyContext();
  context.checkpoints = {checkpoint};
  context.checkpoint_file_system = {
      .kind = base::machine::FileSystemKind::kOtherMount, .type = "virtiofs"};
  const std::vector<Hint> hints = HintsOf(HealthyFrame(), context);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "checkpoint-io");
  EXPECT_EQ(hints.at(0).finding,
            "writing the checkpoint was blocked on IO 3.00 s of its 4.00 s "
            "(75%); its file is on a virtiofs mount.");
}

// A file on a FUSE network mount reads the sampled time of the network.
// The case blocks 1.5 s of a 2 s write by the samples of the network, on
// sshfs. The same time sampled on the disk alone is another resource's, and
// stays quiet.
TEST(HintsTest, AWriteOnAFuseNetworkMountReadsTheSampledNetworkWait) {
  FrameStatistics frame = HealthyFrame();
  frame.products.at(0).write.time = duration<double>(2.0);
  frame.products.at(0).write.io.blocked = duration<double>(0.05);
  frame.products.at(0).write.io.sampled_network_blocked = duration<double>(1.5);
  HintContext context = HealthyContext();
  context.product_file_systems = {
      {.kind = base::machine::FileSystemKind::kNetworkMount,
       .type = "fuse.sshfs"}};
  const std::vector<Hint> hints = HintsOf(frame, context);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "write-io");
  EXPECT_EQ(hints.at(0).finding,
            "writing beauty.exr was blocked on IO 1.50 s of its 2.00 s (75%); "
            "its file is on a network mount (fuse.sshfs).");
  EXPECT_EQ(FigureOf(hints.at(0), "sampled_network_blocked_seconds"), 1.5);

  frame.products.at(0).write.io.sampled_network_blocked = duration<double>(0.0);
  frame.products.at(0).write.io.sampled_disk_blocked = duration<double>(1.5);
  EXPECT_TRUE(HintsOf(frame, context).empty());
}

// A sampled wait is a FUSE mount's. A write to a local disk, or to a FUSE
// mount of an unknown type, keeps the PSI time alone, and stays quiet.
TEST(HintsTest, ASampledWaitOfAnotherMountIsQuiet) {
  FrameStatistics frame = HealthyFrame();
  frame.products.at(0).write.time = duration<double>(2.0);
  frame.products.at(0).write.io.blocked = duration<double>(0.05);
  frame.products.at(0).write.io.sampled_disk_blocked = duration<double>(1.5);
  HintContext context = HealthyContext();
  EXPECT_TRUE(HintsOf(frame, context).empty());
  context.product_file_systems = {
      {.kind = base::machine::FileSystemKind::kOtherMount,
       .type = "fuse.unknown"}};
  EXPECT_TRUE(HintsOf(frame, context).empty());
}

// Without PSI, the sampled time stands alone, and the hint reads no
// blocked_seconds.
TEST(HintsTest, ALoadWithoutPsiFiresOnItsSampledWait) {
  HintContext context = HealthyContext();
  context.load = LoadOf(duration<double>(3.0));
  context.load->io.blocked = std::nullopt;
  context.load->io.sampled_disk_blocked = duration<double>(2.1);
  context.scene_file_system = {
      .kind = base::machine::FileSystemKind::kOtherMount, .type = "virtiofs"};
  const std::vector<Hint> hints = HintsOf(HealthyFrame(), context);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "load-io");
  EXPECT_EQ(FigureOf(hints.at(0), "blocked_seconds"), std::nullopt);
  EXPECT_EQ(FigureOf(hints.at(0), "sampled_disk_blocked_seconds"), 2.1);
}

// write-io stays quiet for a phase under a second, which is not worth a
// change of the system. The case blocks all of a 0.5 s write.
TEST(HintsTest, AShortPhaseBlockedOnIoIsQuiet) {
  FrameStatistics frame = HealthyFrame();
  frame.products.at(0).write.time = duration<double>(0.5);
  frame.products.at(0).write.io.blocked = duration<double>(0.5);
  EXPECT_TRUE(HintsOf(frame, HealthyContext()).empty());
}

// network-buffer fires when devices waited for their films on a capped
// buffer: the films crawl. The case waits 6 s of 40 s, 15%, on buffers
// capped at 208 KiB.
TEST(HintsTest, DevicesWaitingForTheirFilmsOnACappedBufferFire) {
  NodeLink link = HealthyLink();
  link.film_wait = duration<double>(6.0);
  link.buffer_ceiling = 208U * kKiB;
  const std::vector<Hint> hints = LinkHintsOf(link);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "network-buffer");
  EXPECT_EQ(hints.at(0).render_node, base::identity::HostName("render02"));
  EXPECT_EQ(hints.at(0).finding,
            "the devices of render02 waited 6.00 s of their 40.00 s of render "
            "(15%) for a film still being sent, 864 MiB received from it "
            "in the frame; umbra wants 5.96 MiB for the connection's "
            "buffers, and a kernel caps them at 208 KiB.");
  EXPECT_EQ(hints.at(0).remedy,
            "Raise the kernel's limits to the size umbra asks for, on this "
            "machine and on render02:\nsysctl -w net.core.rmem_max=6250000 "
            "net.core.wmem_max=6250000");
}

// network-buffer stays quiet when the buffer is not capped. The case has
// the same waits, on a buffer that may grow to what umbra wants. The films
// are slow for a reason no limit of a kernel explains.
TEST(HintsTest, DevicesWaitingForTheirFilmsOnAnUncappedBufferAreQuiet) {
  NodeLink link = HealthyLink();
  link.film_wait = duration<double>(6.0);
  EXPECT_TRUE(LinkHintsOf(link).empty());
}

// network-buffer stays quiet when the devices hardly waited. The case caps
// the buffer, with waits of 0.5 s of 40 s. That costs nothing worth a
// change of the system.
TEST(HintsTest, ACappedBufferTheDevicesHardlyWaitedOnIsQuiet) {
  NodeLink link = HealthyLink();
  link.buffer_ceiling = 208U * kKiB;
  EXPECT_TRUE(LinkHintsOf(link).empty());
}

// retransmissions fires when many segments were sent again. The case sends
// 2,314 of 128,402 segments again, 1.8%.
TEST(HintsTest, SegmentsSentAgainToARenderNodeFire) {
  NodeLink link = HealthyLink();
  link.segments_retransmitted = base::quantity::SegmentCount(2'314);
  const std::vector<Hint> hints = LinkHintsOf(link);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "retransmissions");
  EXPECT_EQ(hints.at(0).finding,
            "1.8% of the TCP segments sent to render02 during the frame were "
            "sent again (2,314 of 128,402); a healthy link sends almost none "
            "again.");
  EXPECT_EQ(hints.at(0).remedy,
            "Check the link and its MTU, on this machine and on render02:\n"
            "ethtool -S <interface> | grep -iE 'err|drop'\nip link show "
            "<interface>\ntracepath render02");
}

// too-few-passes fires when the frame has fewer passes than devices. The
// case renders one pass on three render nodes of 4, 2 and 1 devices. 6 of
// the 7 devices have nothing to render, and the render node of 4 suffices.
TEST(HintsTest, FewerPassesThanDevicesFire) {
  const std::optional<Hint> hint = TooFewPassesHint({
      .passes = base::quantity::PassTotal(1),
      .devices = base::quantity::DeviceCount(7),
      .render = duration<double>(2.5),
      .announced = {base::quantity::DeviceCount(2),
                    base::quantity::DeviceCount(4),
                    base::quantity::DeviceCount(1)},
  });
  ASSERT_TRUE(hint.has_value());
  EXPECT_EQ(hint->rule, "too-few-passes");
  EXPECT_TRUE(hint->render_node.IsEmpty());
  ASSERT_EQ(hint->figures.size(), 3U);
  EXPECT_EQ(hint->figures.at(0).name, "passes");
  EXPECT_EQ(hint->figures.at(0).value, 1.0);
  EXPECT_EQ(hint->figures.at(1).name, "devices");
  EXPECT_EQ(hint->figures.at(1).value, 7.0);
  EXPECT_EQ(hint->figures.at(2).name, "idle_devices");
  EXPECT_EQ(hint->figures.at(2).value, 6.0);
  EXPECT_EQ(hint->finding,
            "the frame has 1 pass for 7 devices that fit it: 6 devices had "
            "none to render.");
  EXPECT_EQ(hint->remedy,
            "Join fewer render nodes to --cluster: 1 render node of the most "
            "devices suffices for 1 pass;\nor spread the frames over "
            "machines, with --frames=A..B on each.");
}

// The too-few-passes remedy counts the render nodes that suffice, those of
// the most devices first. The case spreads 5 passes over render nodes of
// 4, 2 and 1 devices: the render nodes of 4 and 2 suffice.
TEST(HintsTest, TheRemedyCountsTheRenderNodesThatSuffice) {
  const std::optional<Hint> hint = TooFewPassesHint({
      .passes = base::quantity::PassTotal(5),
      .devices = base::quantity::DeviceCount(7),
      .render = duration<double>(2.5),
      .announced = {base::quantity::DeviceCount(1),
                    base::quantity::DeviceCount(4),
                    base::quantity::DeviceCount(2)},
  });
  ASSERT_TRUE(hint.has_value());
  EXPECT_EQ(hint->remedy,
            "Join fewer render nodes to --cluster: 2 render nodes of the most "
            "devices suffice for 5 passes;\nor spread the frames over "
            "machines, with --frames=A..B on each.");
}

// too-few-passes stays quiet when every device is busy, or the render is
// short. The cases are 7 passes on 7 devices, and a render of 0.5 s. A
// render under a second is not worth the change.
TEST(HintsTest, EnoughPassesOrAShortRenderAreQuiet) {
  EXPECT_FALSE(TooFewPassesHint({.passes = base::quantity::PassTotal(7),
                                 .devices = base::quantity::DeviceCount(7),
                                 .render = duration<double>(30.0),
                                 .announced = {base::quantity::DeviceCount(7)}})
                   .has_value());
  EXPECT_FALSE(TooFewPassesHint({.passes = base::quantity::PassTotal(1),
                                 .devices = base::quantity::DeviceCount(7),
                                 .render = duration<double>(0.5),
                                 .announced = {base::quantity::DeviceCount(7)}})
                   .has_value());
}

// film-interval fires when T is held at the longest, and says the films'
// time went to receiving them. The case has films of 2 s, 95% of it
// receiving them, among 4 render nodes. A 10% budget needs T = 80 s,
// beyond the longest, 60 s. A run of 24 frames is told to render as a
// render farm.
TEST(HintsTest, AFilmIntervalHeldAtTheLongestFiresForTheNetwork) {
  const std::optional<Hint> hint = FilmIntervalHint({
      .render_node = base::identity::HostName("render-02"),
      .film = duration<double>(2.0),
      .fold = duration<double>(0.1),
      .wanted = duration<double>(80.0),
      .render_nodes = base::quantity::RenderNodeCount(4),
      .longest = duration<double>(60.0),
      .budget = base::quantity::Fraction(0.1F),
      .frames = base::quantity::FrameCount(24),
  });
  ASSERT_TRUE(hint.has_value());
  EXPECT_EQ(hint->rule, "film-interval");
  EXPECT_EQ(hint->render_node, base::identity::HostName("render-02"));
  ASSERT_EQ(hint->figures.size(), 4U);
  EXPECT_EQ(hint->figures.at(0).name, "film_seconds");
  EXPECT_EQ(hint->figures.at(0).value, 2.0);
  EXPECT_EQ(hint->figures.at(1).name, "fold_seconds");
  EXPECT_EQ(hint->figures.at(1).value, 0.1);
  EXPECT_EQ(hint->figures.at(2).name, "film_interval_wanted_seconds");
  EXPECT_EQ(hint->figures.at(2).value, 80.0);
  EXPECT_EQ(hint->figures.at(3).name, "render_nodes");
  EXPECT_EQ(hint->figures.at(3).value, 4.0);
  EXPECT_EQ(
      hint->finding,
      "render-02's films took 2.00 s each from the coordinator node's grant "
      "to their fold, 95% of it receiving them: "
      "keeping the films of 4 render nodes within 10% of the "
      "coordinator node's time needs a film interval of 80 s, beyond the "
      "longest, 60 s, at which it was held.");
  EXPECT_EQ(hint->remedy,
            "Render the frames as a render farm: split them across machines, "
            "or smaller clusters, each rendering frames of its own with "
            "--frames=A..B.");
}

// film-interval says when the films' time went mostly to folding them. A
// run of one frame is told how many render nodes keep the films within the
// budget. The case folds 1.5 s of each 2 s film. 4 × 60 s / 80 s gives 3
// render nodes.
TEST(HintsTest, AFilmIntervalHeldAtTheLongestFiresForTheFold) {
  const std::optional<Hint> hint = FilmIntervalHint({
      .render_node = base::identity::HostName("render-02"),
      .film = duration<double>(2.0),
      .fold = duration<double>(1.5),
      .wanted = duration<double>(80.0),
      .render_nodes = base::quantity::RenderNodeCount(4),
      .longest = duration<double>(60.0),
      .budget = base::quantity::Fraction(0.1F),
      .frames = base::quantity::FrameCount(1),
  });
  ASSERT_TRUE(hint.has_value());
  EXPECT_EQ(
      hint->finding,
      "render-02's films took 2.00 s each from the coordinator node's grant "
      "to their fold, 75% of it folding them: keeping the films of 4 "
      "render nodes within 10% of the coordinator node's time needs a film "
      "interval of 80 s, beyond the longest, 60 s, at which it was "
      "held.");
  EXPECT_EQ(hint->remedy,
            "Join fewer render nodes to --cluster: at most 3 keep the films "
            "within 10% of the coordinator node's time.");
}

// film-interval stays quiet when the budget is kept, or no film was
// measured. The cases ask for T = 12 s, within the longest, and measure
// films of 0 s.
TEST(HintsTest, AFilmIntervalWithinTheLongestIsQuiet) {
  EXPECT_FALSE(
      FilmIntervalHint({.render_node = base::identity::HostName("render-02"),
                        .film = duration<double>(0.3),
                        .fold = duration<double>(0.0),
                        .wanted = duration<double>(12.0),
                        .render_nodes = base::quantity::RenderNodeCount(4),
                        .longest = duration<double>(60.0),
                        .budget = base::quantity::Fraction(0.1F),
                        .frames = base::quantity::FrameCount(1)})
          .has_value());
  EXPECT_FALSE(
      FilmIntervalHint({.render_node = base::identity::HostName("render-02"),
                        .film = duration<double>(0.0),
                        .fold = duration<double>(0.0),
                        .wanted = duration<double>(80.0),
                        .render_nodes = base::quantity::RenderNodeCount(4),
                        .longest = duration<double>(60.0),
                        .budget = base::quantity::Fraction(0.1F),
                        .frames = base::quantity::FrameCount(1)})
          .has_value());
}

// device-throttled fires when a device ran slowed down a tenth of its
// render or more. The hint names the device, its render node and the
// reason. The case slows gpu0 down 14 s of its 40 s, 12 s of them for its
// power cap.
TEST(HintsTest, ADeviceSlowedDownByItsPowerCapFires) {
  const std::optional<Hint> hint = DeviceThrottledHint({
      .render_node = base::identity::HostName("render-02"),
      .device = "gpu0",
      .rendering = duration<double>(40.0),
      .thermal = duration<double>(2.0),
      .power = duration<double>(12.0),
  });
  ASSERT_TRUE(hint.has_value());
  EXPECT_EQ(hint->rule, "device-throttled");
  EXPECT_EQ(hint->render_node, base::identity::HostName("render-02"));
  EXPECT_EQ(hint->device, "gpu0");
  EXPECT_EQ(hint->finding,
            "gpu0 of render-02 ran slowed down 14.00 s of its 40.00 s of "
            "render (35%), most of it at its power cap.");
  EXPECT_EQ(hint->remedy,
            "Check the GPU's power limit, and raise it up to its "
            "maximum:\nnvidia-smi -q -d POWER\nnvidia-smi -pl <watts>");
}

// A device slowed down by heat is told to check the machine's cooling.
// A device seldom slowed down, or for a short render, is quiet.
TEST(HintsTest, ADeviceSlowedDownByHeatFiresAndASeldomOneIsQuiet) {
  const DeviceThrottle hot{
      .render_node = base::identity::HostName("render-01"),
      .device = "cpu0",
      .rendering = duration<double>(40.0),
      .thermal = duration<double>(4.0),
      .power = duration<double>(0.0),
  };
  const std::optional<Hint> hint = DeviceThrottledHint(hot);
  ASSERT_TRUE(hint.has_value());
  EXPECT_EQ(hint->remedy,
            "Check the machine's cooling, and the device's "
            "temperature:\nsensors\nnvidia-smi -q -d TEMPERATURE");
  DeviceThrottle seldom = hot;
  seldom.thermal = duration<double>(3.0);
  EXPECT_FALSE(DeviceThrottledHint(seldom).has_value());
  DeviceThrottle short_render = hot;
  short_render.rendering = duration<double>(0.5);
  short_render.thermal = duration<double>(0.5);
  EXPECT_FALSE(DeviceThrottledHint(short_render).has_value());
}

// device-share fires for a device that rendered too few passes beside the
// fastest device of its render node. The hint names the device and its
// render node, and the --devices that leaves it out. The case renders 1,024
// passes in 40 s: gpu0 renders 1,014 of them and cpu0 renders 10, 1.0% as
// many.
TEST(HintsTest, ADeviceOfASmallShareFires) {
  const std::vector<Hint> hints = DeviceShareHints(DeviceShares{
      .render_node = base::identity::HostName("render-02"),
      .rendering = duration<double>(40.0),
      .devices =
          {
              {.device = "cpu0", .passes = base::quantity::PassTotal(10)},
              {.device = "gpu0", .passes = base::quantity::PassTotal(1014)},
          },
  });
  ASSERT_EQ(hints.size(), 1U);
  const Hint& hint = hints.front();
  EXPECT_EQ(hint.rule, "device-share");
  EXPECT_EQ(hint.render_node, base::identity::HostName("render-02"));
  EXPECT_EQ(hint.device, "cpu0");
  ASSERT_EQ(hint.figures.size(), 4U);
  EXPECT_EQ(hint.figures.at(0).name, "device_passes");
  EXPECT_EQ(hint.figures.at(0).value, 10.0);
  EXPECT_EQ(hint.figures.at(1).name, "fastest_device_passes");
  EXPECT_EQ(hint.figures.at(1).value, 1014.0);
  EXPECT_EQ(hint.figures.at(2).name, "render_node_passes");
  EXPECT_EQ(hint.figures.at(2).value, 1024.0);
  EXPECT_EQ(hint.figures.at(3).name, "render_seconds");
  EXPECT_EQ(hint.figures.at(3).value, 40.0);
  EXPECT_EQ(hint.finding,
            "cpu0 of render-02 rendered 10 of the frame's passes, 1.0% as "
            "many as gpu0's 1,014: too few to pay for what it costs the other "
            "devices.");
  EXPECT_EQ(hint.remedy,
            "Render on the other devices alone, with umbra render or umbra "
            "join on render-02:\n--devices=gpu0");
}

// device-share fires once for each device below the threshold, and each
// remedy leaves every one of them out. The case renders 1,000 passes on two
// NUMA nodes and two GPUs: cpu0 and cpu1 render 10 each.
TEST(HintsTest, EachDeviceOfASmallShareFiresAndEveryOneIsLeftOut) {
  const std::vector<Hint> hints = DeviceShareHints(DeviceShares{
      .render_node = base::identity::HostName("render-01"),
      .rendering = duration<double>(60.0),
      .devices =
          {
              {.device = "cpu0", .passes = base::quantity::PassTotal(10)},
              {.device = "cpu1", .passes = base::quantity::PassTotal(10)},
              {.device = "gpu0", .passes = base::quantity::PassTotal(490)},
              {.device = "gpu1", .passes = base::quantity::PassTotal(490)},
          },
  });
  ASSERT_EQ(hints.size(), 2U);
  EXPECT_EQ(hints.at(0).device, "cpu0");
  EXPECT_EQ(hints.at(1).device, "cpu1");
  for (const Hint& hint : hints) {
    EXPECT_EQ(hint.remedy,
              "Render on the other devices alone, with umbra render or umbra "
              "join on render-01:\n--devices=gpu0,gpu1");
  }
}

// device-share draws the line at 5% of the fastest device's passes. The
// cases render 20 and 19 passes on cpu0 beside 400 on gpu0.
TEST(HintsTest, ADeviceFiresBelowATwentiethOfTheFastest) {
  DeviceShares shares{
      .render_node = base::identity::HostName("render-01"),
      .rendering = duration<double>(40.0),
      .devices =
          {
              {.device = "cpu0", .passes = base::quantity::PassTotal(20)},
              {.device = "gpu0", .passes = base::quantity::PassTotal(400)},
          },
  };
  EXPECT_TRUE(DeviceShareHints(shares).empty());
  shares.devices.front().passes = base::quantity::PassTotal(19);
  EXPECT_EQ(DeviceShareHints(shares).size(), 1U);
}

// device-share compares each device with the fastest, so many devices of
// one speed are quiet, however small each one's share. The case renders
// 960 passes on 24 GPUs, 40 each: 4.2% of the passes each.
TEST(HintsTest, ManyDevicesOfOneSpeedAreQuiet) {
  DeviceShares shares{
      .render_node = base::identity::HostName("render-01"),
      .rendering = duration<double>(40.0),
      .devices = {},
  };
  for (int gpu = 0; gpu < 24; ++gpu) {
    shares.devices.push_back({.device = "gpu" + std::to_string(gpu),
                              .passes = base::quantity::PassTotal(40)});
  }
  EXPECT_TRUE(DeviceShareHints(shares).empty());
}

// device-share stays quiet when the fastest device rendered fewer than 20
// passes: then one pass is more than 5% of them, and a device with none may
// have had no pass to take. The cases render 1 and 19 passes on gpu0 and
// none on cpu0, as a frame of too few passes does. At 20, cpu0 fires.
TEST(HintsTest, TooFewPassesToTellAreQuiet) {
  DeviceShares shares{
      .render_node = base::identity::HostName("render-01"),
      .rendering = duration<double>(2.0),
      .devices =
          {
              {.device = "cpu0", .passes = base::quantity::PassTotal(0)},
              {.device = "gpu0", .passes = base::quantity::PassTotal(1)},
          },
  };
  EXPECT_TRUE(DeviceShareHints(shares).empty());
  shares.devices.back().passes = base::quantity::PassTotal(19);
  EXPECT_TRUE(DeviceShareHints(shares).empty());
  shares.devices.back().passes = base::quantity::PassTotal(20);
  EXPECT_EQ(DeviceShareHints(shares).size(), 1U);
}

// device-share stays quiet where every device pays, where the render node
// has one device or rendered no pass, and where its render is short. The
// shares of the first case are 30% and 70%.
TEST(HintsTest, DevicesThatEachPayOrAShortRenderAreQuiet) {
  const DeviceShares balanced{
      .render_node = base::identity::HostName("render-01"),
      .rendering = duration<double>(40.0),
      .devices =
          {
              {.device = "cpu0", .passes = base::quantity::PassTotal(300)},
              {.device = "gpu0", .passes = base::quantity::PassTotal(700)},
          },
  };
  EXPECT_TRUE(DeviceShareHints(balanced).empty());
  DeviceShares alone = balanced;
  alone.devices = {
      {.device = "gpu0", .passes = base::quantity::PassTotal(700)},
  };
  EXPECT_TRUE(DeviceShareHints(alone).empty());
  DeviceShares none = balanced;
  none.devices = {
      {.device = "cpu0", .passes = base::quantity::PassTotal(0)},
      {.device = "gpu0", .passes = base::quantity::PassTotal(0)},
  };
  EXPECT_TRUE(DeviceShareHints(none).empty());
  DeviceShares short_render = balanced;
  short_render.devices.front().passes = base::quantity::PassTotal(1);
  short_render.rendering = duration<double>(0.5);
  EXPECT_TRUE(DeviceShareHints(short_render).empty());
}

// A hint's info line indents each line of the remedy under the finding. The
// case has a remedy of two lines.
TEST(HintsTest, ALineIndentsItsRemedyUnderItsFinding) {
  const Hint hint{
      .rule = "cpu-limit",
      .render_node = {},
      .device = {},
      .figures = {},
      .finding = "the limit held umbra back.",
      .remedy = "Give it more:\npodman run --cpus=32 ...",
  };
  EXPECT_EQ(HintLine(hint),
            "hint: the limit held umbra back.\n      Give it more:\n"
            "      podman run --cpus=32 ...");
}

// Two hints are the same finding when their rule, render node and device
// match, whatever their figures. The run writes a finding once, though each
// frame measures it anew. The case changes the figures, then the render node,
// then the device.
TEST(HintsTest, AFindingIsTheSameForTheSameRuleRenderNodeAndDevice) {
  Hint first;
  first.rule = "network-buffer";
  first.render_node = base::identity::HostName("render02");
  Hint again = first;
  again.figures = {{.name = "film_wait_seconds", .value = 3.0}};
  Hint other = first;
  other.render_node = base::identity::HostName("render03");
  Hint device = first;
  device.device = "gpu1";
  EXPECT_TRUE(IsSameFinding(first, again));
  EXPECT_FALSE(IsSameFinding(first, other));
  EXPECT_FALSE(IsSameFinding(first, device));
}

}  // namespace
}  // namespace umbra::contract::metric
