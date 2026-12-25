// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks how `umbra stats --compare` compares a run with a base run
// (apps/umbra/stats_compare.h). The tests check that:
// - one frame shows each phase's new time, then the base's and the change;
// - a phase of a second or more that changed by over 5% is marked;
// - a figure that shows the same in both runs shows no change;
// - devices are matched by their name, summed over the render nodes, and a
//   device of one run alone is named;
// - the passes per second and the rays per second of the devices of one name
//   are both sums, and a device that was never busy adds no rays per second;
// - several frames show the totals of the frames in both runs, a line per
//   frame, and the frames only one run holds;
// - a total is marked by its time per frame, not by its sum;
// - consecutive frames that one run alone holds are named as a range;
// - runs that share no frame are refused, naming each run's frames;
// - a base of another scene is named beside its build, with a warning;
// - a frame and the totals compare the IO figures both runs hold, and leave
//   out those zero in both;
// - the JSON holds each run's identity and totals, each frame's pair of
//   figures, and the frames one run alone holds.
//
// The tests write the reports themselves, with only the fields that the
// comparison reads.

#include "stats_compare.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "stats_fields.h"
#include "stats_files.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

namespace umbra::umbra {
namespace {

using ::umbra::base::core::ErrorCode;
using ::umbra::stats::ComparedReport;
using ::umbra::stats::CompareText;
using ::umbra::stats::FrameFile;
using ::umbra::stats::MarkStyle;

// The figures of one frame of a run, as its report holds them.
struct Figures {
  // The run's build.
  std::string_view umbra = "0.5.0";
  // See umbra.
  std::string_view commit = "a1b2c3d4e5f6";
  // The scene the run rendered.
  std::string_view scene = "examples/cornell_box.usda";
  // The frame's time code, as JSON: a number, or null.
  std::string_view frame = "1001";
  // The frame's time, and its phases' times, in seconds.
  double seconds = 31.2;
  // See seconds.
  double render = 30.1;
  // See seconds.
  double denoise = 0.845;
  // See seconds.
  double write = 0.096;
  // See seconds.
  double sync = 2.31;
  // See seconds.
  double commit_seconds = 3.12;
  // The coordinator node's peak memory.
  std::uint64_t peak_rss_bytes = 1073741824;
  // The passes of cpu0, the time it rendered them, and its time waiting.
  std::uint64_t passes = 384;
  // See passes.
  double device_seconds = 30.72;
  // See passes.
  double waiting = 0.7;
  // More members of render node 1, each with a trailing comma: its films'
  // bytes and its load.
  std::string_view node_members;
  // More members of the product's write, each with a leading comma: its IO.
  std::string_view write_members;
  // More members of the product, each with a leading comma: its pixels.
  std::string_view product_members;
  // More members of cpu0, each with a trailing comma: its rays.
  std::string_view device_members;
};

// The report of the frame that `figures` describe, rendered by render node
// 1 on cpu0.
FrameFile Frame(const Figures& figures) {
  const std::string text = std::format(
      R"({{"schema":1,"run":{{"umbra":"{}","commit":"{}",)"
      R"("scene":"{}","settings":"/Render/final"}},)"
      R"("frame":{},"seconds":{},"render_seconds":{},"peak_rss_bytes":{},)"
      R"("products":[{{"file":"beauty.exr"{},"denoise":{{"seconds":{}}},)"
      R"("write":{{"seconds":{}{}}}}}],)"
      R"("render_nodes":[{{"number":1,"host":"render-01",{})"
      R"("sync":{{"seconds":{}}},"commit_seconds":{},)"
      R"("devices":[{{"name":"cpu0","kind":"cpu",{}"passes":{},)"
      R"("products":[{{"passes":{},"seconds":{}}}],)"
      R"("waiting_seconds":{}}}]}}]}})",
      figures.umbra, figures.commit, figures.scene, figures.frame,
      figures.seconds, figures.render, figures.peak_rss_bytes,
      figures.product_members, figures.denoise, figures.write,
      figures.write_members, figures.node_members, figures.sync,
      figures.commit_seconds, figures.device_members, figures.passes,
      figures.passes, figures.device_seconds, figures.waiting);
  auto report = base::bridge::json::Parse(text);
  EXPECT_TRUE(report.has_value()) << report.error().message();
  return {.path = {},
          .report = report.has_value() ? std::move(*report)
                                       : base::bridge::json::Value()};
}

// The frame of the base run, and the same frame of a run by a later build,
// which renders it faster.
const Figures kBase{};
const Figures kFaster{
    .umbra = "0.6.0",
    .commit = "0fcdbdb02ceb",
    .seconds = 27.8,
    .render = 26.7,
    .denoise = 0.851,
    .write = 0.094,
    .sync = 2.28,
    .commit_seconds = 1.40,
    .peak_rss_bytes = 1181116006,
    .device_seconds = 26.6667,
    .waiting = 0.3,
    .node_members = {},
    .write_members = {},
    .product_members = {},
    .device_members = {},
};

// Each figure shows its new value, the base's and the change. The render and
// the commit are marked. The write changed by 2% and took under a second, and
// the sync changed by 1%, so neither is.
TEST(StatsCompareTest, AFrameShowsEachPhaseNewFirstThenTheBaseAndTheChange) {
  const std::vector<FrameFile> base = {Frame(kBase)};
  const std::vector<FrameFile> current = {Frame(kFaster)};
  const auto text = CompareText(base, current, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_EQ(*text,
            "Run: examples/cornell_box.usda, /Render/final\n"
            "  base: umbra 0.5.0 (a1b2c3d4e5f6)\n"
            "  new: umbra 0.6.0 (0fcdbdb02ceb)\n"
            "Frame 1001: 27.80 s (was 31.20 s, −11%)\n"
            "  render: 26.70 s (was 30.10 s, −11%) *\n"
            "  denoise: 851 ms (was 845 ms, +1%)\n"
            "  write: 94 ms (was 96 ms, −2%)\n"
            "  sync: 2.28 s (was 2.31 s, −1%)\n"
            "  commit: 1.40 s (was 3.12 s, −55%) *\n"
            "  peak RSS: 1.1 GiB (was 1 GiB, +10%), coordinator node\n"
            "Device cpu0\n"
            "  rate: 14.4 passes/s (was 12.5 passes/s, +15%)\n"
            "  waiting: 300 ms (was 700 ms, −57%)\n");
}

// The rays of cpu0 over 100 pixels at 384 passes: 4 rays per sample.
constexpr std::string_view kRays =
    R"("rays":{"camera":38400,"bounce":76800,"shadow":38400},)";

// `figures` with 100 pixels in its product, and cpu0's rays.
Figures WithRays(Figures figures) {
  figures.product_members = R"(,"pixels":100)";
  figures.device_members = kRays;
  return figures;
}

// A device compares its rays, their rays per sample and their rate, without
// a mark. The rays per sample are the same in both runs and the rate is higher,
// so the device is faster and the scene is not simpler. The totals of several
// frames compare the rays of the whole run.
TEST(StatsCompareTest, ADeviceAndTheTotalsCompareTheirRays) {
  const std::vector<FrameFile> base = {Frame(WithRays(kBase))};
  const std::vector<FrameFile> current = {Frame(WithRays(kFaster))};
  const auto text = CompareText(base, current, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_TRUE(text->contains(
      "\n  rays: 153,600 (was 153,600), 4.0 per sample (was 4.0, 0%), "
      "5.8 krays/s (was 5.0 krays/s, +15%)\n"))
      << *text;

  Figures second_base = WithRays(kBase);
  second_base.frame = "1002";
  Figures second = WithRays(kFaster);
  second.frame = "1002";
  const std::vector<FrameFile> bases = {Frame(WithRays(kBase)),
                                        Frame(second_base)};
  const std::vector<FrameFile> currents = {Frame(WithRays(kFaster)),
                                           Frame(second)};
  const auto totals = CompareText(bases, currents, MarkStyle::kNone);
  ASSERT_TRUE(totals.has_value()) << totals.error().message();
  EXPECT_TRUE(totals->contains(
      "\n  rays: 307,200 (was 307,200), 4.0 per sample (was 4.0, 0%), "
      "5.8 krays/s (was 5.1 krays/s, +13%)\n"))
      << *totals;
}

// A frame of `seconds`, of which `render` rendered, at time code `frame`.
// Its other figures are kBase's.
FrameFile FrameAt(std::string_view frame, double seconds, double render) {
  Figures figures = kBase;
  figures.frame = frame;
  figures.seconds = seconds;
  figures.render = render;
  figures.denoise = 0.5;
  figures.write = 0.1;
  return Frame(figures);
}

// The runs share frames 1 and 2, so the totals cover those two alone. Frame 3
// is only in the base and frame 4 only in the new run, and each is named.
TEST(StatsCompareTest, FramesShowTheTotalsOfThoseInBothAndALineEach) {
  const std::vector<FrameFile> base = {
      FrameAt("1", 10.0, 8.0),
      FrameAt("2", 12.0, 9.0),
      FrameAt("3", 11.0, 8.0),
  };
  const std::vector<FrameFile> current = {
      FrameAt("1", 9.0, 7.0),
      FrameAt("2", 10.0, 8.0),
      FrameAt("4", 9.0, 7.0),
  };
  const auto text = CompareText(base, current, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_EQ(*text,
            "Run: examples/cornell_box.usda, /Render/final\n"
            "  base: umbra 0.5.0 (a1b2c3d4e5f6)\n"
            "  new: umbra 0.5.0 (a1b2c3d4e5f6)\n"
            "Frames 1 to 2: 2 frames in both\n"
            "  render: 15.00 s (was 17.00 s, −12%), 7.50 s per frame "
            "(was 8.50 s) *\n"
            "  denoise: 1.00 s (was 1.00 s), 500 ms per frame (was 500 ms)\n"
            "  write: 200 ms (was 200 ms), 100 ms per frame (was 100 ms)\n"
            "  sync: 4.62 s (was 4.62 s), 2.31 s per frame (was 2.31 s)\n"
            "  commit: 6.24 s (was 6.24 s), 3.12 s per frame (was 3.12 s)\n"
            "  slowest frame: 2, 10.00 s (was 12.00 s, −17%)\n"
            "  peak RSS: 1 GiB (was 1 GiB), coordinator node\n"
            "Frame 1: 9.00 s (was 10.00 s, −10%)\n"
            "Frame 2: 10.00 s (was 12.00 s, −17%)\n"
            "Only in the base: frame 3\n"
            "Only in the new run: frame 4\n");
}

// The mark of a total looks at the mean time per frame, so that a long run does
// not mark what one frame would not.
TEST(StatsCompareTest, ATotalIsMarkedByItsTimeAFrame) {
  // Each frame renders in 600 ms in the base, and in 300 ms in the new run.
  // That is half the time, but under a second per frame. So the line has no
  // mark, though the base's sum is 1.80 s.
  const std::vector<FrameFile> base = {
      FrameAt("1", 1.0, 0.6),
      FrameAt("2", 1.0, 0.6),
      FrameAt("3", 1.0, 0.6),
  };
  const std::vector<FrameFile> current = {
      FrameAt("1", 0.7, 0.3),
      FrameAt("2", 0.7, 0.3),
      FrameAt("3", 0.7, 0.3),
  };
  const auto text = CompareText(base, current, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_TRUE(text->contains(
      "\n  render: 900 ms (was 1.80 s, −50%), 300 ms per frame (was 600 ms)\n"))
      << *text;
}

// Three frames or more that follow each other are named by the first and the
// last. A long list then stays short.
TEST(StatsCompareTest, ConsecutiveFramesOfOneRunAreNamedAsARange) {
  std::vector<FrameFile> base = {FrameAt("1", 1.0, 0.6)};
  for (const std::string_view frame : {"5", "25", "26", "27", "28"}) {
    base.push_back(FrameAt(frame, 1.0, 0.6));
  }
  const std::vector<FrameFile> current = {FrameAt("1", 1.0, 0.6)};
  const auto text = CompareText(base, current, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_TRUE(text->ends_with("\nOnly in the base: frames 5, 25 to 28\n"))
      << *text;
}

// A frame rendered by two render nodes, each with a cpu0 of `passes`
// passes in 10 s and 100 ms waiting. The first also holds `device`, if any.
FrameFile TwoRenderNodes(std::uint64_t passes, std::string_view device) {
  const std::string cpu =
      std::format(R"({{"name":"cpu0","kind":"cpu","passes":{0},)"
                  R"("products":[{{"passes":{0},"seconds":10.0}}],)"
                  R"("waiting_seconds":0.1}})",
                  passes);
  const std::string other =
      device.empty()
          ? std::string()
          : std::format(R"(,{{"name":"{}","kind":"gpu","passes":10,)"
                        R"("products":[{{"passes":10,"seconds":10.0}}],)"
                        R"("waiting_seconds":0.0}})",
                        device);
  const std::string text = std::format(
      R"({{"schema":1,"run":{{"umbra":"0.5.0","commit":"a1b2c3d4e5f6",)"
      R"("scene":"examples/cornell_box.usda","settings":"/Render/final"}},)"
      R"("frame":null,"seconds":12.0,"render_seconds":10.0,)"
      R"("render_nodes":[{{"number":1,"devices":[{0}{1}]}},)"
      R"({{"number":2,"devices":[{0}]}}]}})",
      cpu, other);
  auto report = base::bridge::json::Parse(text);
  EXPECT_TRUE(report.has_value()) << report.error().message();
  return {.path = {},
          .report = report.has_value() ? std::move(*report)
                                       : base::bridge::json::Value()};
}

// Two render nodes each have a cpu0. Their rates add up, 15 and 15 passes per
// second to 30, and so do their waits. The base alone has a gpu0, which is
// named.
TEST(StatsCompareTest, DevicesAreSummedOverTheRenderNodesByTheirName) {
  const std::vector<FrameFile> base = {TwoRenderNodes(100, "gpu0")};
  const std::vector<FrameFile> current = {TwoRenderNodes(150, "")};
  const auto text = CompareText(base, current, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_TRUE(
      text->ends_with("Device cpu0\n"
                      "  rate: 30.0 passes/s (was 20.0 passes/s, +50%)\n"
                      "  waiting: 200 ms (was 200 ms)\n"
                      "Device gpu0: only in the base\n"))
      << *text;
}

// What the cpu0 of one render node did over a frame of 100 pixels.
struct Cpu {
  // The passes it rendered.
  std::uint64_t passes;
  // The time it spent on them in seconds, its waits included.
  double seconds;
  // The part of that time it waited for passes, in seconds.
  double waiting;
  // The rays it traced, all from the camera.
  std::uint64_t rays;
};

// A frame rendered by one render node for each of `cpus`, its cpu0.
FrameFile FrameOfCpus(std::span<const Cpu> cpus) {
  std::string nodes;
  for (const Cpu& cpu : cpus) {
    nodes += std::format(
        R"({}{{"devices":[{{"name":"cpu0","kind":"cpu","passes":{},)"
        R"("rays":{{"camera":{},"bounce":0,"shadow":0}},)"
        R"("products":[{{"passes":{},"seconds":{},"waiting_seconds":{}}}],)"
        R"("waiting_seconds":{}}}]}})",
        nodes.empty() ? "" : ",", cpu.passes, cpu.rays, cpu.passes, cpu.seconds,
        cpu.waiting, cpu.waiting);
  }
  const std::string text = std::format(
      R"({{"schema":1,"run":{{"umbra":"0.5.0","commit":"a1b2c3d4e5f6",)"
      R"("scene":"examples/cornell_box.usda","settings":"/Render/final"}},)"
      R"("frame":null,"seconds":12.0,"render_seconds":10.0,)"
      R"("products":[{{"file":"beauty.exr","pixels":100}}],)"
      R"("render_nodes":[{}]}})",
      nodes);
  auto report = base::bridge::json::Parse(text);
  EXPECT_TRUE(report.has_value()) << report.error().message();
  return {.path = {},
          .report = report.has_value() ? std::move(*report)
                                       : base::bridge::json::Value()};
}

// A cpu0 that renders 10 passes per second. It is busy for 8 s of its 10 s, so
// it traces its 40,000 rays at 5,000 per second.
constexpr Cpu kCpu{
    .passes = 100, .seconds = 10.0, .waiting = 2.0, .rays = 40000};

// Both rates of a device are sums over the render nodes. The new run has one
// render node more, with an equal cpu0, so both double. The rays per sample
// stay, since the paths are as long.
TEST(StatsCompareTest, ARenderNodeMoreDoublesBothRatesOfItsDevice) {
  const std::vector<Cpu> one = {kCpu};
  const std::vector<Cpu> two = {kCpu, kCpu};
  const std::vector<FrameFile> base = {FrameOfCpus(one)};
  const std::vector<FrameFile> current = {FrameOfCpus(two)};
  const auto text = CompareText(base, current, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_TRUE(text->ends_with(
      "Device cpu0\n"
      "  rate: 20.0 passes/s (was 10.0 passes/s, +100%)\n"
      "  rays: 80,000 (was 40,000, +100%), 4.0 per sample (was 4.0, 0%), "
      "10.0 krays/s (was 5.0 krays/s, +100%)\n"
      "  waiting: 4.00 s (was 2.00 s, +100%)\n"))
      << *text;
}

// Each device adds its own rays over its own busy time. The second cpu0 is busy
// for 15 s and traces 120,000 rays, 8,000 per second. With the 5,000 of the
// first, that is 13,000 per second. The rays of both over the busy time of both
// would be about 7,000, which is no sum.
TEST(StatsCompareTest, DevicesOfDifferentSpeedsAddUpEachItsOwnRate) {
  const std::vector<Cpu> one = {kCpu};
  const std::vector<Cpu> two = {
      kCpu,
      {.passes = 300, .seconds = 20.0, .waiting = 5.0, .rays = 120000},
  };
  const std::vector<FrameFile> base = {FrameOfCpus(one)};
  const std::vector<FrameFile> current = {FrameOfCpus(two)};
  const auto text = CompareText(base, current, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_TRUE(text->ends_with(
      "Device cpu0\n"
      "  rate: 25.0 passes/s (was 10.0 passes/s, +150%)\n"
      "  rays: 160,000 (was 40,000, +300%), 4.0 per sample (was 4.0, 0%), "
      "13.0 krays/s (was 5.0 krays/s, +160%)\n"
      "  waiting: 7.00 s (was 2.00 s, +250%)\n"))
      << *text;
}

// A device with rays and no busy time adds nothing to the rays per second. The
// second cpu0 waited for all of its time. Its rays count in the total, but no
// time says how fast it traced them, so the rays per second are the first's.
TEST(StatsCompareTest, ADeviceThatWasNeverBusyAddsNoRaysPerSecond) {
  const std::vector<Cpu> one = {kCpu};
  const std::vector<Cpu> two = {
      kCpu,
      {.passes = 100, .seconds = 2.0, .waiting = 2.0, .rays = 40000},
  };
  const std::vector<FrameFile> base = {FrameOfCpus(one)};
  const std::vector<FrameFile> current = {FrameOfCpus(two)};
  const auto text = CompareText(base, current, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_TRUE(text->contains(
      "\n  rays: 80,000 (was 40,000, +100%), 4.0 per sample (was 4.0, 0%), "
      "5.0 krays/s (was 5.0 krays/s)\n"))
      << *text;
}

// Without a frame in common there is nothing to compare. The error lists the
// frames of each run.
TEST(StatsCompareTest, RunsThatShareNoFrameAreRefused) {
  const std::vector<FrameFile> base = {FrameAt("1", 10.0, 8.0),
                                       FrameAt("2", 10.0, 8.0)};
  const std::vector<FrameFile> current = {FrameAt("3", 9.0, 7.0)};
  const auto text = CompareText(base, current, MarkStyle::kNone);
  ASSERT_FALSE(text.has_value());
  EXPECT_EQ(text.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_EQ(text.error().message(),
            "stats: the runs share no frame; the base has frames 1, 2, and "
            "this run has frame 3");
}

// A run may be compared with a run of another scene. The text then says so,
// since the change may come from the scene and not from umbra.
TEST(StatsCompareTest, ABaseOfAnotherSceneIsNamedWithAWarning) {
  Figures other = kBase;
  other.scene = "examples/other.usda";
  const std::vector<FrameFile> base = {Frame(other)};
  const std::vector<FrameFile> current = {Frame(kFaster)};
  const auto text = CompareText(base, current, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_TRUE(text->starts_with(
      "Run: examples/cornell_box.usda, /Render/final\n"
      "  base: umbra 0.5.0 (a1b2c3d4e5f6), examples/other.usda, "
      "/Render/final\n"
      "  new: umbra 0.6.0 (0fcdbdb02ceb)\n"
      "  warning: the base rendered another scene or other settings\n"
      "Frame 1001: "))
      << *text;
}

// A frame at time code `frame` whose render node loaded its stage from NFS,
// blocked for `blocked` seconds, and sent `received` bytes of films. The
// product's write wrote 31.6 MiB to the disk, blocked for 1 ms.
FrameFile FrameWithIo(std::string_view frame, double blocked,
                      std::uint64_t network_read, std::uint64_t received) {
  const std::string node =
      std::format(R"("received_bytes":{},"load":{{"blocked_seconds":{},)"
                  R"("read_bytes":0,"written_bytes":0,"network_read_bytes":{},)"
                  R"("network_written_bytes":0}},)",
                  received, blocked, network_read);
  Figures figures = kBase;
  figures.frame = frame;
  figures.node_members = node;
  figures.write_members =
      R"(,"blocked_seconds":0.001,"read_bytes":0,"written_bytes":33185792)";
  return Frame(figures);
}

// The IO figures follow the phases. The network bytes that the load wrote are
// zero in both runs, and are left out.
TEST(StatsCompareTest, AFrameComparesItsIo) {
  const std::vector<FrameFile> base = {
      FrameWithIo("1001", 0.4, 1073741824, 1048576)};
  const std::vector<FrameFile> current = {
      FrameWithIo("1001", 0.5, 1288490188, 2097152)};
  const auto text = CompareText(base, current, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_TRUE(
      text->contains("  peak RSS: 1 GiB (was 1 GiB), coordinator node\n"
                     "  load blocked: 500 ms (was 400 ms, +25%)\n"
                     "  load network read: 1.2 GiB (was 1 GiB, +20%)\n"
                     "  write blocked: 1 ms (was 1 ms)\n"
                     "  write written: 31.6 MiB (was 31.6 MiB)\n"
                     "  films received: 2 MiB (was 1 MiB, +100%)\n"
                     "Device cpu0\n"))
      << *text;
}

// Over two frames, each IO figure is the sum of the two.
TEST(StatsCompareTest, TheTotalsCompareTheIoSummed) {
  const std::vector<FrameFile> base = {
      FrameWithIo("1", 0.4, 1073741824, 1048576),
      FrameWithIo("2", 0.4, 1073741824, 1048576),
  };
  const std::vector<FrameFile> current = {
      FrameWithIo("1", 0.5, 1288490188, 1048576),
      FrameWithIo("2", 0.5, 1288490188, 1048576),
  };
  const auto text = CompareText(base, current, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_TRUE(
      text->contains("  peak RSS: 1 GiB (was 1 GiB), coordinator node\n"
                     "  load blocked: 1.00 s (was 800 ms, +25%)\n"
                     "  load network read: 2.4 GiB (was 2 GiB, +20%)\n"
                     "  write blocked: 2 ms (was 2 ms)\n"
                     "  write written: 63.3 MiB (was 63.3 MiB)\n"
                     "  films received: 2 MiB (was 2 MiB)\n"
                     "Frame 1: "))
      << *text;
}

// `value` as one line of compact JSON, or empty when it is null.
std::string JsonOf(const base::bridge::json::Value* UMBRA_NULLABLE value) {
  if (value == nullptr) {
    return {};
  }
  const auto text = base::bridge::json::Serialize(*value);
  return text.has_value() ? *text : std::string();
}

// The JSON says the same as the text of the same runs: the totals of frames 1
// and 2, the pair of each, and frames 3 and 4 as those of one run.
TEST(StatsCompareTest, TheJsonHoldsTotalsPairsAndTheFramesOfOneRun) {
  const std::vector<FrameFile> base = {
      FrameAt("1", 10.0, 8.0),
      FrameAt("2", 12.0, 9.0),
      FrameAt("3", 11.0, 8.0),
  };
  const std::vector<FrameFile> current = {
      FrameAt("1", 9.0, 7.0),
      FrameAt("2", 10.0, 8.0),
      FrameAt("4", 9.0, 7.0),
  };
  const auto report = ComparedReport(base, current);
  ASSERT_TRUE(report.has_value()) << report.error().message();
  EXPECT_EQ(
      JsonOf(base::bridge::json::Find(*report, "base")),
      R"({"run":{"umbra":"0.5.0","commit":"a1b2c3d4e5f6",)"
      R"("scene":"examples/cornell_box.usda","settings":"/Render/final"},)"
      R"("frames":2,"seconds":22.0,"render_seconds":17.0,)"
      R"("denoise_seconds":1.0,"write_seconds":0.2,"sync_seconds":4.62,)"
      R"("commit_seconds":6.24,"peak_rss_bytes":1073741824})");
  EXPECT_EQ(
      JsonOf(base::bridge::json::Find(*report, "new")),
      R"({"run":{"umbra":"0.5.0","commit":"a1b2c3d4e5f6",)"
      R"("scene":"examples/cornell_box.usda","settings":"/Render/final"},)"
      R"("frames":2,"seconds":19.0,"render_seconds":15.0,)"
      R"("denoise_seconds":1.0,"write_seconds":0.2,"sync_seconds":4.62,)"
      R"("commit_seconds":6.24,"peak_rss_bytes":1073741824})");
  EXPECT_EQ(JsonOf(base::bridge::json::Find(*report, "only_in_base")), "[3]");
  // Reports without IO figures give none.
  EXPECT_FALSE(JsonOf(&*report).contains("load_"));
  EXPECT_FALSE(JsonOf(&*report).contains("received_bytes"));
  EXPECT_EQ(JsonOf(base::bridge::json::Find(*report, "only_in_new")), "[4]");
  const base::bridge::json::Value* const frames =
      base::bridge::json::Find(*report, "frames");
  ASSERT_NE(frames, nullptr);
  const auto& pairs = std::get<base::bridge::json::Array>(frames->data());
  ASSERT_EQ(pairs.size(), 2U);
  EXPECT_EQ(JsonOf(&pairs.back()),
            R"({"frame":2,)"
            R"("base":{"seconds":12.0,"render_seconds":9.0,)"
            R"("denoise_seconds":0.5,"write_seconds":0.1,"sync_seconds":2.31,)"
            R"("commit_seconds":3.12,"peak_rss_bytes":1073741824},)"
            R"("new":{"seconds":10.0,"render_seconds":8.0,)"
            R"("denoise_seconds":0.5,"write_seconds":0.1,"sync_seconds":2.31,)"
            R"("commit_seconds":3.12,"peak_rss_bytes":1073741824}})");
}

// The IO figures come after the others, in the totals and in each pair. Those
// that are zero stay, since a script may want them.
TEST(StatsCompareTest, TheJsonHoldsTheIoOfEachRun) {
  const std::vector<FrameFile> base = {
      FrameWithIo("1", 0.4, 1073741824, 1048576)};
  const std::vector<FrameFile> current = {
      FrameWithIo("1", 0.5, 1288490188, 2097152)};
  const auto report = ComparedReport(base, current);
  ASSERT_TRUE(report.has_value()) << report.error().message();
  EXPECT_TRUE(
      JsonOf(base::bridge::json::Find(*report, "new"))
          .ends_with(R"("peak_rss_bytes":1073741824,)"
                     R"("load_blocked_seconds":0.5,"load_read_bytes":0,)"
                     R"("load_written_bytes":0,)"
                     R"("load_network_read_bytes":1288490188,)"
                     R"("load_network_written_bytes":0,)"
                     R"("write_blocked_seconds":0.001,)"
                     R"("write_read_bytes":0,)"
                     R"("write_written_bytes":33185792,)"
                     R"("received_bytes":2097152})"))
      << JsonOf(base::bridge::json::Find(*report, "new"));
  const base::bridge::json::Value* const frames =
      base::bridge::json::Find(*report, "frames");
  ASSERT_NE(frames, nullptr);
  EXPECT_TRUE(
      JsonOf(&std::get<base::bridge::json::Array>(frames->data()).front())
          .contains(R"("load_network_read_bytes":1073741824,)"));
}

}  // namespace
}  // namespace umbra::umbra
