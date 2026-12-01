// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the hints of include/umbra/delegate/hints.h, at its public
// seam: HintsOf, from a frame's statistics and the state of the system,
// both built by hand, to the hints they fire. A rule is right when it fires
// where both its figures agree, with the finding and the remedy written
// out here in full, and stays quiet where only one of them does, or where
// the phase is too short to be worth a change of the system. A healthy
// frame fires none.

#include "umbra/delegate/hints.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

#include "umbra/core/io_wait.h"
#include "umbra/core/system_figures.h"
#include "umbra/delegate/frame_statistics.h"
#include "umbra/device/worker_figures.h"

namespace umbra::delegate {
namespace {

using std::chrono::duration;

// A GiB, a MiB and a KiB.
constexpr std::uint64_t kGiB = 1024ULL * 1024 * 1024;
constexpr std::uint64_t kMiB = 1024ULL * 1024;
constexpr std::uint64_t kKiB = 1024;

// The size umbra wants for a data connection's buffers.
constexpr std::uint64_t kWanted = 6'250'000;

// A frame of 40 s with one product, beauty.exr, written in 100 ms, and no
// worker: healthy, as long as its system is.
FrameStatistics HealthyFrame() {
  FrameStatistics frame;
  frame.time = duration<double>(40.0);
  frame.peak_rss_bytes = 4 * kGiB;
  ProductStatistics product;
  product.file = "beauty.exr";
  product.render.time = duration<double>(38.0);
  product.write.time = duration<double>(0.1);
  product.write.io.blocked = duration<double>(0.01);
  product.write.io.written_bytes = 33 * kMiB;
  frame.products.push_back(product);
  return frame;
}

// A worker, render02, whose connections are healthy: its buffers may grow
// to what umbra wants, and it sent almost nothing again.
device::WorkerFigures HealthyWorker() {
  return {
      .name = "render02",
      .devices = {"gpu0"},
      .passes = 0,
      .sent_bytes = 905'969'664,
      .received_bytes = 96,
      .network = std::chrono::milliseconds(300),
      .work = std::chrono::seconds(1),
      .rendering = {},
      .segments_sent = 128'402,
      .segments_retransmitted = 2,
      .buffer_wanted = kWanted,
      .send_buffer_ceiling = kWanted,
      .receive_buffer_ceiling = kWanted,
  };
}

// A load of the stage that took `time`, none of it blocked.
LoadStatistics LoadOf(duration<double> time) {
  LoadStatistics load;
  load.time = time;
  load.io.blocked = duration<double>(0.0);
  return load;
}

// A context with no limit, local files, and the load of a frame after the
// first.
HintContext HealthyContext() {
  HintContext context;
  context.system.major_faults = 12;
  context.system.cpus = 32;
  context.product_file_systems = {""};
  return context;
}

TEST(HintsTest, AHealthyFrameFiresNone) {
  FrameStatistics frame = HealthyFrame();
  frame.commit.time = duration<double>(4.0);
  frame.commit.workers.push_back(HealthyWorker());
  HintContext context = HealthyContext();
  context.load = LoadOf(duration<double>(0.4));
  EXPECT_TRUE(HintsOf(frame, context).empty());
}

TEST(HintsTest, AMemoryLimitReachedWithMajorFaultsFires) {
  FrameStatistics frame = HealthyFrame();
  frame.peak_rss_bytes = 16'965'120'819;  // 15.8 GiB.
  HintContext context = HealthyContext();
  context.system.major_faults = 18'400;
  context.system.memory_limit = 16 * kGiB;
  context.system.memory_limit_reached = 37;
  const std::vector<Hint> hints = HintsOf(frame, context);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "memory-limit");
  EXPECT_EQ(hints.at(0).finding,
            "18,400 major page faults in the frame; the container's memory "
            "limit, 16.0 GiB, was reached 37 times, against a peak RSS of "
            "15.8 GiB.");
  // Half again above the limit, the larger of the two: 24 GiB.
  EXPECT_EQ(hints.at(0).remedy,
            "Raise the container's memory limit half again above the larger "
            "of the two:\npodman run --memory=24g ...\ndocker run "
            "--memory=24g ...");
}

// Reaching the limit without reading pages back from the disk held the
// render back in nothing a hint can show.
TEST(HintsTest, AMemoryLimitReachedWithFewMajorFaultsIsQuiet) {
  HintContext context = HealthyContext();
  context.system.major_faults = 500;
  context.system.memory_limit = 16 * kGiB;
  context.system.memory_limit_reached = 37;
  EXPECT_TRUE(HintsOf(HealthyFrame(), context).empty());
}

TEST(HintsTest, ACpuLimitThatThrottledTheFrameFires) {
  HintContext context = HealthyContext();
  context.system.cpu_limit = 4.0;
  context.system.throttled = duration<double>(12.0);
  const std::vector<Hint> hints = HintsOf(HealthyFrame(), context);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "cpu-limit");
  EXPECT_EQ(hints.at(0).finding,
            "the container's CPU limit, 4 CPUs, held umbra back 12.00 s of "
            "the frame's 40.00 s (30%); its threads may run on 32 CPUs.");
  EXPECT_EQ(hints.at(0).remedy,
            "Give the container the CPUs umbra runs on:\npodman run "
            "--cpus=32 ...\ndocker run --cpus=32 ...");
}

// A limit of every CPU umbra may run on throttles only work no CPU was
// free for: raising it would change nothing.
TEST(HintsTest, ACpuLimitOfEveryCpuIsQuiet) {
  HintContext context = HealthyContext();
  context.system.cpu_limit = 32.0;
  context.system.throttled = duration<double>(12.0);
  EXPECT_TRUE(HintsOf(HealthyFrame(), context).empty());
}

TEST(HintsTest, ALoadBlockedOnANetworkMountFires) {
  HintContext context = HealthyContext();
  context.load = LoadOf(duration<double>(3.0));
  context.load->io.blocked = duration<double>(2.1);
  context.scene_file_system = "nfs";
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

TEST(HintsTest, AWriteBlockedOnTheDiskItWroteToFires) {
  FrameStatistics frame = HealthyFrame();
  frame.products.at(0).write.time = duration<double>(2.0);
  frame.products.at(0).write.io.blocked = duration<double>(1.5);
  const std::vector<Hint> hints = HintsOf(frame, HealthyContext());
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "write-io");
  EXPECT_EQ(hints.at(0).finding,
            "writing beauty.exr was blocked on IO 1.50 s of its 2.00 s (75%), "
            "while umbra wrote 33.0 MiB.");
  EXPECT_EQ(hints.at(0).remedy,
            "Measure the disk while umbra renders:\niostat -x 1\nA %util "
            "near 100 with an w_await above a few ms means the disk is the "
            "limit: write the run to a faster disk.");
}

// Blocked all of its time, but for less than a second: not worth a change
// of the system.
TEST(HintsTest, AShortPhaseBlockedOnIoIsQuiet) {
  FrameStatistics frame = HealthyFrame();
  frame.products.at(0).write.time = duration<double>(0.5);
  frame.products.at(0).write.io.blocked = duration<double>(0.5);
  EXPECT_TRUE(HintsOf(frame, HealthyContext()).empty());
}

TEST(HintsTest, AWorkerOnACappedBufferFires) {
  FrameStatistics frame = HealthyFrame();
  frame.commit.time = duration<double>(4.0);
  device::WorkerFigures worker = HealthyWorker();
  worker.network = std::chrono::milliseconds(2160);
  worker.send_buffer_ceiling = 208 * kKiB;
  frame.commit.workers.push_back(worker);
  const std::vector<Hint> hints = HintsOf(frame, HealthyContext());
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "network-buffer");
  EXPECT_EQ(hints.at(0).worker, "render02");
  EXPECT_EQ(hints.at(0).finding,
            "the connections to render02 took 2.16 s of the commit's 4.00 s "
            "(54%) sending 864.0 MiB, at 400.0 MiB/s; umbra wants 6.0 MiB "
            "for the data connection's send buffer, and this machine's "
            "kernel caps it at 208.0 KiB.");
  EXPECT_EQ(hints.at(0).remedy,
            "Raise the kernel's limits to the size umbra asks for, on this "
            "machine and on render02:\nsysctl -w net.core.rmem_max=6250000 "
            "net.core.wmem_max=6250000");
}

// The same slow commit, on a buffer that may grow to what umbra wants:
// the network is slow for a reason no limit of this machine explains.
TEST(HintsTest, AWorkerOnAnUncappedBufferIsQuiet) {
  FrameStatistics frame = HealthyFrame();
  frame.commit.time = duration<double>(4.0);
  device::WorkerFigures worker = HealthyWorker();
  worker.network = std::chrono::milliseconds(2160);
  frame.commit.workers.push_back(worker);
  EXPECT_TRUE(HintsOf(frame, HealthyContext()).empty());
}

TEST(HintsTest, SegmentsSentAgainToAWorkerFire) {
  FrameStatistics frame = HealthyFrame();
  device::WorkerFigures worker = HealthyWorker();
  worker.segments_retransmitted = 2'314;
  frame.products.at(0).render.workers.push_back(worker);
  const std::vector<Hint> hints = HintsOf(frame, HealthyContext());
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.at(0).rule, "retransmissions");
  EXPECT_EQ(hints.at(0).finding,
            "1.8% of the TCP segments sent to render02 during the render of "
            "beauty.exr were sent again (2,314 of 128,402); a healthy link "
            "sends almost none again.");
  EXPECT_EQ(hints.at(0).remedy,
            "Check the link and its MTU, on this machine and on render02:\n"
            "ethtool -S <interface> | grep -iE 'err|drop'\nip link show "
            "<interface>\ntracepath render02");
}

TEST(HintsTest, ALineIndentsItsRemedyUnderItsFinding) {
  const Hint hint{
      .rule = "cpu-limit",
      .worker = {},
      .figures = {},
      .finding = "the limit held umbra back.",
      .remedy = "Give it more:\npodman run --cpus=32 ...",
  };
  EXPECT_EQ(HintLine(hint),
            "hint: the limit held umbra back.\n      Give it more:\n"
            "      podman run --cpus=32 ...");
}

// The run writes a finding once, though each frame measures it anew.
TEST(HintsTest, AFindingIsTheSameForTheSameRuleAndWorker) {
  Hint first;
  first.rule = "network-buffer";
  first.worker = "render02";
  Hint again = first;
  again.figures = {{.name = "network_seconds", .value = 3.0}};
  Hint other = first;
  other.worker = "render03";
  EXPECT_TRUE(IsSameFinding(first, again));
  EXPECT_FALSE(IsSameFinding(first, other));
}

}  // namespace
}  // namespace umbra::delegate
