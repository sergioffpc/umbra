// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the lines under a phase's line that show what the machine is doing
// (apps/umbra/machine_lines.h). A figure there is the growth of a counter over
// the time between two samples. The tests make up both samples, so each figure
// can be worked out by hand. They check the lines' text:
// - the CPU and memory line's shares, each left out without its source;
// - the arrows and the directions left out when they are zero;
// - the rates, formatted as the log formats them, with one unit for both
//   directions when they share it;
// - the share of the time blocked, capped at 100%, and left out without a
//   source;
// - the larger of a resource's share blocked and its sampled share, for the
//   disk and for the network;
// - the largest of those and the sampled shares of the render nodes of the
//   machine, never their sum, and no share of a render node of another
//   host;
// - a resource left out until it has had traffic, or a sampled wait, since
//   the phase began;
// - the window of the last second, over a ring of samples;
// - the GPU line: the means over the machine's GPUs, the VRAM summed, and
//   the GPUs of other machines and the CPU devices left out;
// - the device lines: their order, their names, the figures each leaves out,
//   and the limit of 8 lines;
// - the figures of waiting marked in reverse video, and the others never.

#include "machine_lines.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "figure_marks.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/machine/live_waits.h"
#include "umbra/base/machine/machine_sample.h"
#include "umbra/base/machine/system_figures.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::umbra {
namespace {

using std::chrono::microseconds;
using std::chrono::milliseconds;
using ::umbra::base::machine::CpuCounters;
using ::umbra::base::machine::DeviceMemory;
using ::umbra::base::machine::HeardWaits;
using ::umbra::base::machine::IoCounters;
using ::umbra::base::machine::LiveDevice;
using ::umbra::base::machine::LiveWaits;
using ::umbra::base::machine::MachineSample;
using ::umbra::base::machine::MemoryCounters;
using ::umbra::base::machine::NodeWaits;
using ::umbra::base::machine::QuotaPeriodCount;
using ::umbra::base::machine::QuotaPeriods;
using ::umbra::base::machine::Slowdown;
using ::umbra::base::quantity::Fraction;
using ::umbra::diagnostics::FigureMarks;
using ::umbra::diagnostics::IsNaturallyBefore;
using ::umbra::diagnostics::Marked;
using ::umbra::diagnostics::SampleWindow;
using Clock = std::chrono::steady_clock;

// The IO line of `window`, drawn once, as at a phase's first redraw.
std::string IoLine(const SampleWindow& window) {
  FigureMarks marks;
  marks.BeginRedraw();
  return diagnostics::IoLine(window, marks);
}

// The CPU and memory line of `window`, drawn once.
std::string CpuMemoryLine(const SampleWindow& window) {
  FigureMarks marks;
  marks.BeginRedraw();
  return diagnostics::CpuMemoryLine(window, marks);
}

// The GPU line of `window`, drawn once.
std::string GpuLine(const SampleWindow& window) {
  FigureMarks marks;
  marks.BeginRedraw();
  return diagnostics::GpuLine(window, marks);
}

// The device lines of `window`, drawn once.
std::vector<std::string> DeviceLines(const SampleWindow& window) {
  FigureMarks marks;
  marks.BeginRedraw();
  return diagnostics::DeviceLines(window, marks);
}

// The time of the phase's first sample.
const Clock::time_point kStart = Clock::time_point(std::chrono::hours(1));

// Counters of `in` and `out` bytes, blocked for `blocked`, with no sampled
// wait.
IoCounters Io(std::uint64_t in, std::uint64_t out,
              std::optional<microseconds> blocked = std::nullopt) {
  return {.in = base::quantity::Bytes(in),
          .out = base::quantity::Bytes(out),
          .blocked = blocked,
          .sampled_blocked = std::nullopt};
}

// The counters of Io, with a wait on a FUSE mount sampled for `sampled`.
IoCounters Sampled(IoCounters counters, microseconds sampled) {
  counters.sampled_blocked = sampled;
  return counters;
}

// A sample at `after` past kStart, with no counters.
MachineSample At(milliseconds after) {
  return {.time = kStart + after,
          .disk = {},
          .network_mounts = {},
          .cluster_link = {},
          .cpu = {},
          .memory = {},
          .devices = {},
          .host = {},
          .node_waits = {}};
}

// Each resource shows its rates and its share blocked. In a second, the disk
// read 150 MB and wrote 30 MB, and was waited on for 350 ms. The network adds
// the 90 MB of the mounts to the 1.1 GB of the connections.
TEST(IoLine, ShowsEachResourceWithItsRatesAndItsShareBlocked) {
  MachineSample first = At(milliseconds(0));
  first.disk = Io(0, 0, microseconds(0));
  first.network_mounts = Io(0, 0, microseconds(0));
  first.cluster_link = Io(0, 0, microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.disk = Io(150'000'000, 30'000'000, microseconds(350'000));
  last.network_mounts = Io(90'000'000, 0, microseconds(600'000));
  last.cluster_link = Io(1'100'000'000, 4'000'000, microseconds(20'000));
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "disk ↓150.0 ↑30.0 MB/s, " + Marked("35% blocked") +
                                " · network ↓1.2 GB/s ↑4.0 MB/s, " +
                                Marked("60% blocked"));
}

// A mount that does not measure its waits, such as SMB, shows its rate alone.
// The samples are half a second apart, so 2 MB are 4 MB/s.
TEST(IoLine, LeavesOutTheShareBlockedWithoutItsSource) {
  MachineSample first = At(milliseconds(0));
  first.network_mounts = Io(0, 0);
  MachineSample last = At(milliseconds(500));
  last.network_mounts = Io(0, 2'000'000);
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "network ↑4.0 MB/s");
}

// NFS adds up the time of requests that run side by side, so 3 s of waiting may
// pass in one second. The line says 100%.
TEST(IoLine, CapsTheShareBlockedAt100Percent) {
  MachineSample first = At(milliseconds(0));
  first.network_mounts = Io(0, 0, microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.network_mounts = Io(1000, 0, microseconds(3'000'000));
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "network ↓1.0 kB/s, " + Marked("100% blocked"));
}

// The network sums the mounts' bytes and the connections' bytes. Its share
// blocked is the larger of the two, which may overlap.
TEST(IoLine, TheNetworkSumsItsBytesAndKeepsTheLargerShareBlocked) {
  MachineSample first = At(milliseconds(0));
  first.network_mounts = Io(0, 0, microseconds(0));
  first.cluster_link = Io(0, 0, microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.network_mounts = Io(3'000'000, 0, microseconds(100'000));
  last.cluster_link = Io(1'000'000, 2'000'000, microseconds(400'000));
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "network ↓4.0 ↑2.0 MB/s, " + Marked("40% blocked"));
}

// A network source without a time blocked, such as SMB, leaves the share to
// the other source.
TEST(IoLine, TheNetworkTakesItsShareBlockedFromTheSourceThatHasOne) {
  MachineSample first = At(milliseconds(0));
  first.network_mounts = Io(0, 0);
  first.cluster_link = Io(0, 0, microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.network_mounts = Io(5'000'000, 0);
  last.cluster_link = Io(0, 0, microseconds(200'000));
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "network ↓5.0 MB/s, 20% blocked");
}

// The kernel's own measure of waits, PSI, counts little of a wait on a virtiofs
// mount (include/umbra/base/machine/io_wait.h). The wait sampler counts it. The
// disk shows the larger share: 60% sampled against PSI's 5%.
TEST(IoLine, TheDiskKeepsItsSampledShareWhenItIsTheLarger) {
  MachineSample first = At(milliseconds(0));
  first.disk = Sampled(Io(0, 0, microseconds(0)), microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.disk =
      Sampled(Io(150'000'000, 0, microseconds(50'000)), microseconds(600'000));
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "disk ↓150.0 MB/s, " + Marked("60% blocked"));
}

// PSI counts a wait on a local disk, and the wait sampler does not. The disk
// keeps PSI's 40% against 10% sampled.
TEST(IoLine, TheDiskKeepsItsPsiShareWhenItIsTheLarger) {
  MachineSample first = At(milliseconds(0));
  first.disk = Sampled(Io(0, 0, microseconds(0)), microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.disk =
      Sampled(Io(150'000'000, 0, microseconds(400'000)), microseconds(100'000));
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "disk ↓150.0 MB/s, " + Marked("40% blocked"));
}

// Without PSI, the sampled share stands alone.
TEST(IoLine, TheDiskShowsItsSampledShareWithoutPsi) {
  MachineSample first = At(milliseconds(0));
  first.disk = Sampled(Io(0, 0), microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.disk = Sampled(Io(1'000'000, 0), microseconds(200'000));
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "disk ↓1.0 MB/s, 20% blocked");
}

// Without PSI, a disk that no sample caught a wait on has no share blocked
// to show. A sampled share of 0% says nothing of a local disk.
TEST(IoLine, TheDiskShowsNoShareWithoutPsiAndWithoutASampledWait) {
  MachineSample first = At(milliseconds(0));
  first.disk = Sampled(Io(0, 0), microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.disk = Sampled(Io(1'000'000, 0), microseconds(0));
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "disk ↓1.0 MB/s");
}

// The network's sampled share, of a FUSE network mount, is 70%. It is
// larger than the mounts' 20% and the connections' 5%.
TEST(IoLine, TheNetworkKeepsItsSampledShareWhenItIsTheLarger) {
  MachineSample first = At(milliseconds(0));
  first.network_mounts = Sampled(Io(0, 0, microseconds(0)), microseconds(0));
  first.cluster_link = Io(0, 0, microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.network_mounts =
      Sampled(Io(3'000'000, 0, microseconds(200'000)), microseconds(700'000));
  last.cluster_link = Io(1'000'000, 0, microseconds(50'000));
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "network ↓4.0 MB/s, " + Marked("70% blocked"));
}

// The network's sampled share is 10%. The connections' 40% is larger, and
// the mounts' 20% too.
TEST(IoLine, TheNetworkKeepsItsOtherSharesWhenTheyAreLarger) {
  MachineSample first = At(milliseconds(0));
  first.network_mounts = Sampled(Io(0, 0, microseconds(0)), microseconds(0));
  first.cluster_link = Io(0, 0, microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.network_mounts =
      Sampled(Io(3'000'000, 0, microseconds(200'000)), microseconds(100'000));
  last.cluster_link = Io(1'000'000, 0, microseconds(400'000));
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "network ↓4.0 MB/s, " + Marked("40% blocked"));
}

// No counter holds the bytes of a virtiofs or FUSE mount. A resource that
// umbra waited on shows all the same, at a rate of zero.
TEST(IoLine, ShowsAResourceWithASampledWaitAndNoTraffic) {
  MachineSample first = At(milliseconds(0));
  first.disk = Sampled(Io(500, 500, microseconds(0)), microseconds(0));
  first.network_mounts = Sampled(Io(0, 0), microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.disk = Sampled(Io(500, 500, microseconds(0)), microseconds(430'000));
  last.network_mounts = Sampled(Io(0, 0), microseconds(0));
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "disk 0.0 B/s, " + Marked("43% blocked"));
}

// A resource that the phase has not used is left out. The disk moved 500 bytes
// each way before the phase began, and none since. Its share blocked alone does
// not make it show.
TEST(IoLine, LeavesOutAResourceWithoutTrafficSinceThePhaseBegan) {
  MachineSample first = At(milliseconds(0));
  first.disk = Io(500, 500, microseconds(0));
  first.cluster_link = Io(0, 0, microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.disk = Io(500, 500, microseconds(100'000));
  last.cluster_link = Io(0, 1000, microseconds(0));
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "network ↑1.0 kB/s, 0% blocked");
}

// One sample gives no growth, so no rate. Two samples without traffic give no
// resource to show.
TEST(IoLine, IsEmptyWithoutTrafficOrWithASingleSample) {
  MachineSample first = At(milliseconds(0));
  first.disk = Io(500, 500, microseconds(0));
  SampleWindow window(first);
  EXPECT_EQ(IoLine(window), "");
  window.Add(At(milliseconds(100)));
  EXPECT_EQ(IoLine(window), "");
}

// A resource with traffic earlier in the phase but none in the last second
// still shows, at a rate of zero.
TEST(IoLine, ShowsAResourceIdleInTheLastSecondAtZero) {
  MachineSample first = At(milliseconds(0));
  first.disk = Io(0, 0, microseconds(0));
  SampleWindow window(first);
  for (int tenth = 1; tenth <= 30; ++tenth) {
    MachineSample sample = At(milliseconds(100 * tenth));
    sample.disk = Io(1000, 0, microseconds(0));
    window.Add(sample);
  }

  EXPECT_EQ(IoLine(window), "disk 0.0 B/s, 0% blocked");
}

// A render node `id` of host `host`, whose sampler caught `before` on the
// disk at the heartbeat a second before `heard`, and `latest` at `heard`.
// It caught nothing on the network. Its first heartbeat was the one before.
LiveWaits NodeWaited(std::string_view host, std::uint32_t id,
                     milliseconds before, milliseconds latest,
                     Clock::time_point heard) {
  const NodeWaits then{.disk = before, .network = microseconds(0)};
  return {
      .host = base::identity::HostName(std::string(host)),
      .render_node = base::identity::RenderNodeId{id},
      .latest = {.waits = {.disk = latest, .network = microseconds(0)},
                 .heard = heard},
      .before =
          HeardWaits{.waits = then, .heard = heard - std::chrono::seconds(1)},
      .first = then,
  };
}

// A render node of the machine, first heard after the phase began, waited
// half of the second between its last two heartbeats on the disk. The
// process waited on nothing and moved no byte. The disk shows the render
// node's share.
TEST(IoLine, TheDiskShowsTheShareOfARenderNodeOfTheMachine) {
  MachineSample first = At(milliseconds(0));
  first.host = base::identity::HostName("render-01");
  first.disk = Sampled(Io(500, 0, microseconds(0)), microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.host = first.host;
  last.disk = Sampled(Io(500, 0, microseconds(0)), microseconds(0));
  last.node_waits = {NodeWaited("render-01", 1, milliseconds(100),
                                milliseconds(600), last.time)};
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "disk 0.0 B/s, " + Marked("50% blocked"));
}

// The process's own sampled share is 30% and a render node's of the machine
// is 50%. The two may overlap, so the line shows the larger, not their sum.
TEST(IoLine, TakesTheLargerOfTheProcesssShareAndARenderNodesNeverTheSum) {
  MachineSample first = At(milliseconds(0));
  first.host = base::identity::HostName("render-01");
  first.disk = Sampled(Io(0, 0, microseconds(0)), microseconds(0));
  first.node_waits = {NodeWaited("render-01", 1, milliseconds(0),
                                 milliseconds(100), first.time)};
  MachineSample last = At(milliseconds(1000));
  last.host = first.host;
  last.disk = Sampled(Io(1'000'000, 0, microseconds(0)), microseconds(300'000));
  last.node_waits = {NodeWaited("render-01", 1, milliseconds(100),
                                milliseconds(600), last.time)};
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "disk ↓1.0 MB/s, " + Marked("50% blocked"));
}

// With several render nodes of the machine, the largest share stands for
// them all: 45% against 20%.
TEST(IoLine, TakesTheLargestShareOfTheRenderNodesOfTheMachine) {
  MachineSample first = At(milliseconds(0));
  first.host = base::identity::HostName("render-01");
  MachineSample last = At(milliseconds(1000));
  last.host = first.host;
  last.node_waits = {
      NodeWaited("render-01", 1, milliseconds(0), milliseconds(200), last.time),
      NodeWaited("render-01", 2, milliseconds(0), milliseconds(450), last.time),
  };
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "disk 0.0 B/s, " + Marked("45% blocked"));
}

// A render node of another machine waits on that machine's disk. The line
// is the same as without it: the disk's PSI share alone, and no network.
TEST(IoLine, ARenderNodeOfAnotherHostChangesNothing) {
  MachineSample first = At(milliseconds(0));
  first.host = base::identity::HostName("render-01");
  first.disk = Io(0, 0, microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.host = first.host;
  last.disk = Io(1'000'000, 0, microseconds(100'000));
  SampleWindow without(first);
  without.Add(last);
  last.node_waits = {NodeWaited("render-02", 1, milliseconds(0),
                                milliseconds(900), last.time)};
  last.node_waits.front().latest.waits.network = milliseconds(800);
  SampleWindow with(first);
  with.Add(last);

  EXPECT_EQ(IoLine(with), "disk ↓1.0 MB/s, 10% blocked");
  EXPECT_EQ(IoLine(with), IoLine(without));
}

// A render node at its first heartbeat has no share yet, and one whose
// sampler has no source has none at all. Neither shows a resource.
TEST(IoLine, ARenderNodeWithoutTwoTimesShowsNothing) {
  MachineSample first = At(milliseconds(0));
  first.host = base::identity::HostName("render-01");
  MachineSample last = At(milliseconds(1000));
  last.host = first.host;
  LiveWaits once =
      NodeWaited("render-01", 1, milliseconds(0), milliseconds(0), last.time);
  once.before = std::nullopt;
  LiveWaits without_source =
      NodeWaited("render-01", 2, milliseconds(0), milliseconds(0), last.time);
  without_source.latest.waits = {.disk = std::nullopt, .network = std::nullopt};
  without_source.first = without_source.latest.waits;
  last.node_waits = {once, without_source};
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "");
}

// The rates are over the last second: the window drops the samples older
// than a second before the newest.
TEST(SampleWindow, KeepsTheLastSecond) {
  MachineSample first = At(milliseconds(0));
  first.disk = Io(0, 0);
  SampleWindow window(first);
  for (std::uint64_t tenth = 1; tenth <= 20; ++tenth) {
    MachineSample sample = At(milliseconds(100 * tenth));
    // 1 MB in each of the first ten tenths, 2 MB in each of the next ten.
    const std::uint64_t mb = tenth <= 10 ? tenth : 10 + (2 * (tenth - 10));
    sample.disk = Io(mb * 1'000'000, 0);
    window.Add(sample);
  }

  EXPECT_EQ(window.oldest().time, kStart + milliseconds(1000));
  EXPECT_EQ(window.first().time, kStart);
  EXPECT_EQ(IoLine(window), "disk ↓20.0 MB/s");
}

// The counts of a CPU quota of which `passed` periods passed, and which stopped
// the cgroup in `throttled` of them.
QuotaPeriods Periods(std::uint64_t passed, std::uint64_t throttled) {
  return {.passed = QuotaPeriodCount(passed),
          .throttled = QuotaPeriodCount(throttled)};
}

// The CPU counters of a cgroup that ran `usage` on `cpus` CPUs, throttled as
// `periods` counts and stalled for `pressure`.
CpuCounters Cpu(microseconds usage, std::optional<double> cpus,
                std::optional<QuotaPeriods> periods,
                std::optional<microseconds> pressure) {
  return {.usage = usage,
          .cpus = cpus,
          .quota_periods = periods,
          .pressure = pressure};
}

// A cgroup that holds `held` bytes of `limit`, stalled for `stalled`.
MemoryCounters Memory(std::uint64_t held, std::uint64_t limit,
                      std::optional<microseconds> stalled) {
  return {.held = base::quantity::Bytes(held),
          .limit = base::quantity::Bytes(limit),
          .stalled = stalled};
}

// Four CPUs, of which the cgroup used 3.76 s in a second: 94% busy. The
// quota stopped it in 3 of 25 periods, and its threads waited 50 ms for a CPU.
// It holds 68% of its memory, and waited 30 ms for memory.
TEST(CpuMemoryLine, ShowsEveryFigure) {
  MachineSample first = At(milliseconds(0));
  first.cpu = Cpu(microseconds(0), 4.0, Periods(0, 0), microseconds(0));
  first.memory = Memory(0, 100, microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.cpu =
      Cpu(microseconds(3'760'000), 4.0, Periods(25, 3), microseconds(50'000));
  last.memory = Memory(68, 100, microseconds(30'000));
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(CpuMemoryLine(window),
            "cpu 94% busy, 12% throttled, 5% pressure · ram 68%, 3% stalled");
}

// The share throttled is that of the quota's periods, and not of the time. The
// kernel adds up the throttled time over the CPUs, so that time may grow faster
// than the clock. The case reads the cpu.stat of a cgroup that the quota
// stopped on eight CPUs at once, for 60 ms of 4 periods in 10. The throttled
// time grows by 1.92 s in a second, and the share is 40%.
TEST(CpuMemoryLine, ShowsTheShareOfThePeriodsThrottled) {
  MachineSample first = At(milliseconds(0));
  first.cpu.quota_periods = base::machine::ParseQuotaPeriods(
      "nr_periods 50\nnr_throttled 20\nthrottled_usec 9600000\n");
  MachineSample last = At(milliseconds(1000));
  last.cpu.quota_periods = base::machine::ParseQuotaPeriods(
      "nr_periods 60\nnr_throttled 24\nthrottled_usec 11520000\n");
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(CpuMemoryLine(window), "cpu " + Marked("40% throttled"));
}

// Without a quota there is no throttled, and without PSI no pressure and
// no stalled. The line holds what is left.
TEST(CpuMemoryLine, LeavesOutTheFiguresWithoutASource) {
  MachineSample first = At(milliseconds(0));
  first.cpu = Cpu(microseconds(0), 2.0, std::nullopt, std::nullopt);
  first.memory = Memory(0, 1000, std::nullopt);
  MachineSample last = At(milliseconds(500));
  last.cpu = Cpu(microseconds(500'000), 2.0, std::nullopt, std::nullopt);
  last.memory = Memory(250, 1000, std::nullopt);
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(CpuMemoryLine(window), "cpu 50% busy · ram 25%");
}

// The memory shows from the first sample, the shares over time from the
// second.
TEST(CpuMemoryLine, ShowsTheMemoryAloneFromOneSample) {
  MachineSample first = At(milliseconds(0));
  first.cpu = Cpu(microseconds(0), 2.0, Periods(0, 0), microseconds(0));
  first.memory = Memory(500, 1000, microseconds(0));
  const SampleWindow window(first);

  EXPECT_EQ(CpuMemoryLine(window), "ram 50%");
}

// Without a cgroup, a sample has no figure of the CPU or the memory, and there
// is no line.
TEST(CpuMemoryLine, IsEmptyWithoutACgroup) {
  SampleWindow window(At(milliseconds(0)));
  window.Add(At(milliseconds(1000)));

  EXPECT_EQ(CpuMemoryLine(window), "");
}

// Busy is capped at 100%. The counter and the clock are not read at the same
// instant, so the CPU time may come out a little above what the CPUs can give.
TEST(CpuMemoryLine, CapsTheSharesAt100Percent) {
  MachineSample first = At(milliseconds(0));
  first.cpu = Cpu(microseconds(0), 1.0, std::nullopt, std::nullopt);
  MachineSample last = At(milliseconds(1000));
  last.cpu = Cpu(microseconds(1'100'000), 1.0, std::nullopt, std::nullopt);
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(CpuMemoryLine(window), "cpu 100% busy");
}

// The figures of waiting over 25% are marked, each on its own. The CPU's
// use and the memory used are never marked, however high.
TEST(CpuMemoryLine, MarksTheFiguresOfWaitingThatHoldTheRenderBack) {
  MachineSample first = At(milliseconds(0));
  first.cpu = Cpu(microseconds(0), 1.0, Periods(0, 0), microseconds(0));
  first.memory = Memory(0, 100, microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.cpu =
      Cpu(microseconds(1'000'000), 1.0, Periods(25, 3), microseconds(310'000));
  last.memory = Memory(99, 100, microseconds(250'000));
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(CpuMemoryLine(window), "cpu 100% busy, 12% throttled, " +
                                       Marked("31% pressure") + " · ram 99%, " +
                                       Marked("25% stalled"));
}

// A figure keeps its mark from one redraw to the next until it falls below
// 15%.
TEST(IoLine, KeepsTheMarkOfAShareBlockedUntilItFallsBelow15Percent) {
  MachineSample first = At(milliseconds(0));
  first.disk = Io(0, 0, microseconds(0));
  SampleWindow window(first);
  FigureMarks marks;
  const auto redrawn = [&window, &marks](std::uint64_t tenth,
                                         std::uint64_t blocked) {
    MachineSample sample = At(milliseconds(1000 * tenth));
    sample.disk = Io(1000 * tenth, 0, microseconds(blocked));
    window.Add(sample);
    marks.BeginRedraw();
    return diagnostics::IoLine(window, marks);
  };

  EXPECT_EQ(redrawn(1, 300'000), "disk ↓1.0 kB/s, " + Marked("30% blocked"));
  EXPECT_EQ(redrawn(2, 500'000), "disk ↓1.0 kB/s, " + Marked("20% blocked"));
  EXPECT_EQ(redrawn(3, 600'000), "disk ↓1.0 kB/s, 10% blocked");
  EXPECT_EQ(redrawn(4, 800'000), "disk ↓1.0 kB/s, 20% blocked");
}

// Device `device` of render node `number` on `node`, heard at `heard` past
// kStart, having waited `waited` in all.
LiveDevice Device(std::string_view node, std::uint32_t number,
                  std::string_view device, milliseconds heard,
                  milliseconds waited) {
  return {.node = base::identity::HostName(std::string(node)),
          .render_node = base::identity::RenderNodeId{number},
          .named = {.device = std::string(device),
                    .memory = device.starts_with("gpu") ? DeviceMemory::kVram
                                                        : DeviceMemory::kRam,
                    .figures = {.waited = waited,
                                .memory_used = std::nullopt,
                                .memory_total = std::nullopt,
                                .slowdown = std::nullopt,
                                .busy = std::nullopt,
                                .throttled = std::nullopt,
                                .others = std::nullopt}},
          .heard = kStart + heard,
          .before = std::nullopt};
}

// A window whose newest sample holds `after`, each device with its wait in
// `before` as the heartbeat before, as the board keeps it.
SampleWindow DevicesWindow(const std::vector<LiveDevice>& before,
                           std::vector<LiveDevice> after) {
  for (LiveDevice& device : after) {
    for (const LiveDevice& earlier : before) {
      if (earlier.render_node == device.render_node &&
          earlier.named.device == device.named.device) {
        device.before = base::machine::HeardWait{
            .waited = earlier.named.figures.waited, .heard = earlier.heard};
      }
    }
  }
  MachineSample last = At(milliseconds(1000));
  last.devices = std::move(after);
  return SampleWindow(last);
}

// The share waited is the growth of the time waited over the time between
// two heartbeats. The memory is used over total, named for its kind, and
// the slowdown shows only with a reason.
TEST(DeviceLines, ShowsEachDevicesShareWaitedMemoryAndSlowdown) {
  LiveDevice cpu =
      Device("render-01", 1, "cpu1", milliseconds(1000), milliseconds(530));
  cpu.named.figures.memory_used = base::quantity::Bytes(62);
  cpu.named.figures.memory_total = base::quantity::Bytes(100);
  cpu.named.figures.slowdown = Slowdown::kThermal;
  LiveDevice gpu =
      Device("render-02", 2, "gpu0", milliseconds(1000), milliseconds(980));
  gpu.named.figures.memory_used = base::quantity::Bytes(29);
  gpu.named.figures.memory_total = base::quantity::Bytes(100);
  gpu.named.figures.slowdown = Slowdown::kNone;
  const SampleWindow window = DevicesWindow(
      {Device("render-01", 1, "cpu1", milliseconds(0), milliseconds(500)),
       Device("render-02", 2, "gpu0", milliseconds(0), milliseconds(500))},
      {cpu, gpu});

  EXPECT_EQ(DeviceLines(window),
            (std::vector<std::string>{
                "render-01 cpu1   3% waiting, ram 62%, " +
                    Marked("throttled: thermal"),
                "render-02 gpu0  " + Marked("48% waiting") + ", vram 29%"}));
}

// A device heard once has no share yet, and one without memory figures
// shows none. A device with no figure at all shows its name alone.
TEST(DeviceLines, LeavesOutTheFiguresADeviceLacks) {
  LiveDevice power =
      Device("render-01", 1, "gpu0", milliseconds(1000), milliseconds(0));
  power.named.figures.waited = std::nullopt;
  power.named.figures.slowdown = Slowdown::kPower;
  LiveDevice silent =
      Device("render-01", 1, "gpu1", milliseconds(1000), milliseconds(0));
  silent.named.figures.waited = std::nullopt;
  const SampleWindow window = DevicesWindow(
      {},
      {power, silent,
       Device("render-01", 1, "cpu0", milliseconds(1000), milliseconds(0))});

  EXPECT_EQ(
      DeviceLines(window),
      (std::vector<std::string>{"render-01 cpu0",
                                "render-01 gpu0 " + Marked("throttled: power"),
                                "render-01 gpu1"}));
}

// Render nodes go by name in natural order, then by number. Within one, the
// CPU devices go before the GPU devices, each by index. Two render nodes of
// one name take their numbers after it.
TEST(DeviceLines, OrdersByRenderNodeThenDeviceAndNamesTwinsByNumber) {
  const auto devices = [](milliseconds heard) {
    return std::vector<LiveDevice>{
        Device("render-10", 4, "cpu0", heard, milliseconds(0)),
        Device("render-2", 5, "gpu10", heard, milliseconds(0)),
        Device("render-2", 5, "gpu2", heard, milliseconds(0)),
        Device("render-2", 3, "cpu0", heard, milliseconds(0)),
        Device("render-2", 5, "cpu1", heard, milliseconds(0)),
    };
  };
  const SampleWindow window =
      DevicesWindow(devices(milliseconds(0)), devices(milliseconds(1000)));

  EXPECT_EQ(DeviceLines(window), (std::vector<std::string>{
                                     "render-2#3 cpu0    0% waiting",
                                     "render-2#5 cpu1    0% waiting",
                                     "render-2#5 gpu2    0% waiting",
                                     "render-2#5 gpu10   0% waiting",
                                     "render-10 cpu0     0% waiting",
                                 }));
}

// Past 8 devices, the 7 that waited most show, in the same order, and a
// last line counts the rest and their largest share.
TEST(DeviceLines, ShowsTheSevenThatWaitedMostPastEight) {
  std::vector<LiveDevice> before;
  std::vector<LiveDevice> after;
  for (std::uint32_t node = 1; node <= 10; ++node) {
    const std::string name = std::format("render-{:02}", node);
    before.push_back(
        Device(name, node, "cpu0", milliseconds(0), milliseconds(0)));
    after.push_back(Device(name, node, "cpu0", milliseconds(1000),
                           milliseconds(10 * node)));
  }
  const SampleWindow window = DevicesWindow(before, after);

  EXPECT_EQ(DeviceLines(window), (std::vector<std::string>{
                                     "render-04 cpu0   4% waiting",
                                     "render-05 cpu0   5% waiting",
                                     "render-06 cpu0   6% waiting",
                                     "render-07 cpu0   7% waiting",
                                     "render-08 cpu0   8% waiting",
                                     "render-09 cpu0   9% waiting",
                                     "render-10 cpu0  10% waiting",
                                     "… 3 more devices, at most 3% waiting",
                                 }));
}

// The share waited of the devices not shown is marked as theirs would be.
TEST(DeviceLines, MarksTheLargestShareWaitedOfTheDevicesNotShown) {
  std::vector<LiveDevice> before;
  std::vector<LiveDevice> after;
  for (std::uint32_t node = 1; node <= 9; ++node) {
    const std::string name = std::format("render-{}", node);
    before.push_back(
        Device(name, node, "cpu0", milliseconds(0), milliseconds(0)));
    after.push_back(Device(name, node, "cpu0", milliseconds(1000),
                           milliseconds(500 + (10 * node))));
  }
  const SampleWindow window = DevicesWindow(before, after);

  EXPECT_EQ(DeviceLines(window).back(),
            "… 2 more devices, at most " + Marked("52% waiting"));
}

// Before a render node has said anything of its devices, there is no line of
// one.
TEST(DeviceLines, IsEmptyWithoutDevices) {
  const SampleWindow window = DevicesWindow({}, {});

  EXPECT_TRUE(DeviceLines(window).empty());
}

// Natural order holds "render-01" and "render-1" equal, since both numbers are
// 1. Their devices still never mix: the characters of the names order the two
// render nodes, and the devices of each stay together.
TEST(DeviceLines, KeepsApartRenderNodesNaturalOrderHoldsEqual) {
  const auto devices = [](milliseconds heard) {
    return std::vector<LiveDevice>{
        Device("render-1", 2, "cpu0", heard, milliseconds(0)),
        Device("render-01", 1, "cpu1", heard, milliseconds(0)),
        Device("render-1", 2, "cpu1", heard, milliseconds(0)),
        Device("render-01", 1, "cpu0", heard, milliseconds(0)),
    };
  };
  const SampleWindow window =
      DevicesWindow(devices(milliseconds(0)), devices(milliseconds(1000)));

  EXPECT_EQ(DeviceLines(window), (std::vector<std::string>{
                                     "render-01 cpu0   0% waiting",
                                     "render-01 cpu1   0% waiting",
                                     "render-1 cpu0    0% waiting",
                                     "render-1 cpu1    0% waiting",
                                 }));
}

// GPU `device` of render node 1 on `node`, busy, throttled and taken by
// others for the shares given, with `used` of 100 bytes of VRAM in use.
LiveDevice Gpu(std::string_view node, std::string_view device,
               std::optional<Fraction> busy, std::optional<Fraction> throttled,
               std::optional<Fraction> others, std::uint64_t used) {
  LiveDevice gpu = Device(node, 1, device, milliseconds(1000), milliseconds(0));
  gpu.named.figures.busy = busy;
  gpu.named.figures.throttled = throttled;
  gpu.named.figures.others = others;
  gpu.named.figures.memory_used = base::quantity::Bytes(used);
  gpu.named.figures.memory_total = base::quantity::Bytes(100);
  return gpu;
}

// A window whose one sample, of host `host`, holds `devices`.
SampleWindow HostWindow(std::string_view host,
                        std::vector<LiveDevice> devices) {
  MachineSample sample = At(milliseconds(1000));
  sample.devices = std::move(devices);
  sample.host = base::identity::HostName(std::string(host));
  return SampleWindow(sample);
}

// The shares are the means over the machine's GPUs, and the VRAM is the
// memory used over the total, both summed. The GPUs of another machine and
// the CPU devices count for nothing.
TEST(GpuLine, ShowsTheMeansOverTheMachinesGpus) {
  const SampleWindow window = HostWindow(
      "render-01",
      {Gpu("render-01", "gpu0", Fraction(0.90F), Fraction(0.0F),
           Fraction(0.10F), 60),
       Gpu("render-01", "gpu1", Fraction(0.86F), Fraction(0.18F),
           Fraction(0.20F), 100),
       Gpu("render-02", "gpu0", Fraction(0.0F), Fraction(1.0F), Fraction(1.0F),
           0),
       Device("render-01", 1, "cpu0", milliseconds(1000), milliseconds(0))});

  EXPECT_EQ(GpuLine(window),
            "gpu 88% busy, 9% throttled, 15% others · vram 80%");
}

// A share no GPU holds is left out. One that some GPUs hold is their mean.
TEST(GpuLine, LeavesOutTheSharesNoGpuHolds) {
  const SampleWindow window =
      HostWindow("render-01", {Gpu("render-01", "gpu0", Fraction(0.5F),
                                   std::nullopt, Fraction(0.2F), 10),
                               Gpu("render-01", "gpu1", Fraction(0.5F),
                                   std::nullopt, std::nullopt, 40)});

  EXPECT_EQ(GpuLine(window), "gpu 50% busy, 20% others · vram 25%");
}

// Without NVML, a GPU has no figure, and the line has none either.
TEST(GpuLine, IsEmptyWithoutAGpuOrItsFigures) {
  LiveDevice silent =
      Device("render-01", 1, "gpu0", milliseconds(1000), milliseconds(0));
  EXPECT_EQ(GpuLine(HostWindow("render-01", {silent})), "");
  EXPECT_EQ(GpuLine(HostWindow(
                "render-01", {Device("render-01", 1, "cpu0", milliseconds(1000),
                                     milliseconds(0)),
                              Gpu("render-02", "gpu0", Fraction(0.5F),
                                  Fraction(0.5F), Fraction(0.5F), 50)})),
            "");
}

// The shares throttled and taken by others over 25% are marked, each on
// its own. The share busy and the VRAM are never marked, however high.
TEST(GpuLine, MarksTheFiguresOfWaitingThatHoldTheRenderBack) {
  const SampleWindow window =
      HostWindow("render-01", {Gpu("render-01", "gpu0", Fraction(1.0F),
                                   Fraction(0.25F), Fraction(0.40F), 99)});

  EXPECT_EQ(GpuLine(window), "gpu 100% busy, " + Marked("25% throttled") +
                                 ", " + Marked("40% others") + " · vram 99%");
}

// A GPU figure keeps its mark from one redraw to the next until it falls
// below 15%, and the share throttled and the others' keep their own.
TEST(GpuLine, KeepsTheMarkOfEachShareUntilItFallsBelow15Percent) {
  FigureMarks marks;
  const auto redrawn = [&marks](Fraction throttled, Fraction others) {
    marks.BeginRedraw();
    return diagnostics::GpuLine(
        HostWindow("render-01", {Gpu("render-01", "gpu0", std::nullopt,
                                     throttled, others, 0)}),
        marks);
  };

  EXPECT_EQ(redrawn(Fraction(0.30F), Fraction(0.20F)),
            "gpu " + Marked("30% throttled") + ", 20% others · vram 0%");
  EXPECT_EQ(redrawn(Fraction(0.20F), Fraction(0.10F)),
            "gpu " + Marked("20% throttled") + ", 10% others · vram 0%");
  EXPECT_EQ(redrawn(Fraction(0.10F), Fraction(0.30F)),
            "gpu 10% throttled, " + Marked("30% others") + " · vram 0%");
  EXPECT_EQ(redrawn(Fraction(0.20F), Fraction(0.16F)),
            "gpu 20% throttled, " + Marked("16% others") + " · vram 0%");
}

// Numbers in names compare by value, and the rest by character. So 2 comes
// before 10, and 02 before 3. A name comes after one that it begins with, and
// not before itself.
TEST(IsNaturallyBefore, ComparesTheNumbersInNamesByValue) {
  EXPECT_TRUE(IsNaturallyBefore("render-2", "render-10"));
  EXPECT_FALSE(IsNaturallyBefore("render-10", "render-2"));
  EXPECT_TRUE(IsNaturallyBefore("cpu1", "gpu0"));
  EXPECT_TRUE(IsNaturallyBefore("gpu2", "gpu10"));
  EXPECT_TRUE(IsNaturallyBefore("render-02", "render-3"));
  EXPECT_FALSE(IsNaturallyBefore("render-2", "render-2"));
  EXPECT_TRUE(IsNaturallyBefore("render", "render-1"));
}

}  // namespace
}  // namespace umbra::umbra
