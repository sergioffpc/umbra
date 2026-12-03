// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the cluster map (include/umbra/coordinator/cluster_map.h), from
// frames' reports built by hand: the render nodes' percentages of the
// render's passes add up to 100%, and those of each render node's devices
// to its own; a render node lost mid-frame keeps the passes folded from
// its films, split between its devices as the figures it sent before say;
// the rates, the waits, the means and the frames sat out; and its lines.
// Then against a coordinator and render nodes the test plays by hand
// (tests/coordinator/fake_render_node.h): a render node lost mid-frame
// keeps in the map the passes folded from its films, and the map is logged
// once, after the last frame's summary line.

#include "umbra/coordinator/cluster_map.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <numeric>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/cluster/message.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/coordinator/frame_report.h"
#include "umbra/device/device.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node_figures.h"
#include "umbra/render/frame_statistics.h"

namespace umbra::coordinator {
namespace {

using device::DeviceKind;
using render::PhaseTime;
using ::umbra::cluster::MessageKind;
using ::umbra::coordinator::scripted::CoordinatorRun;
using ::umbra::coordinator::scripted::FakeRenderNode;
using ::umbra::coordinator::scripted::Passes;
using ::umbra::delegate::StageRender;

// What one device did in a frame: its passes, its time rendering the
// frame's one product, its waits within it, and its waits in all.
struct Did {
  std::uint64_t passes = 0;
  double seconds = 0.0;
  double waiting = 0.0;
};

// Render node `number` of `host`, whose devices, CPUs, are named by
// `did`'s order and did what it says, all fitting the frame, with the
// passes folded from its films the sum of theirs; its sync and commit
// take `sync` and `commit` seconds, its peak RSS is `rss` and its devices
// hold `held` each.
RenderNodeFrame NodeOf(std::uint32_t number, std::string host,
                       const std::vector<Did>& did, double sync = 1.0,
                       double commit = 0.5, std::uint64_t rss = 0,
                       std::uint64_t held = 0) {
  RenderNodeFrame node;
  node.number = number;
  node.host = std::move(host);
  node.fit = static_cast<std::uint32_t>(did.size());
  remote::RenderNodeFigures figures;
  figures.sync.time = PhaseTime(sync);
  figures.commit = PhaseTime(commit);
  figures.peak_rss_bytes = rss;
  for (std::size_t index = 0; index < did.size(); ++index) {
    const Did& one = did.at(index);
    const std::string name =
        device::DeviceName(DeviceKind::kCpu, static_cast<int>(index));
    node.devices.push_back(
        {.name = name, .kind = DeviceKind::kCpu, .memory_bytes = 0});
    figures.devices.push_back({
        .name = name,
        .fit = render::CommitFit::kFits,
        .commit = {.held_bytes = held},
        .products = {{.passes = one.passes,
                      .time = PhaseTime(one.seconds),
                      .waiting = PhaseTime(one.waiting)}},
        .waiting = PhaseTime(one.waiting),
    });
    node.measures.passes += one.passes;
  }
  node.figures = std::move(figures);
  return node;
}

// The frame `frame` at time code `time_code`, rendered in `seconds` by
// `nodes`.
FrameReport FrameOf(std::uint32_t frame, double time_code, double seconds,
                    std::vector<RenderNodeFrame> nodes) {
  FrameReport report;
  report.frame = frame;
  report.time_code = time_code;
  report.render = PhaseTime(seconds);
  report.render_nodes = std::move(nodes);
  return report;
}

// The sum of `percents`.
template <typename Rows, typename Percent>
std::uint64_t SumOf(const Rows& rows, Percent percent) {
  return std::accumulate(
      rows.begin(), rows.end(), std::uint64_t{0},
      [&](std::uint64_t sum, const auto& row) { return sum + percent(row); });
}

// Three render nodes of a pass each: 34%, 33% and 33%, not 33% thrice.
TEST(ClusterMapTest, TheRenderNodesPercentagesAddUpTo100) {
  const std::vector<FrameReport> frames{
      FrameOf(0, 1001.0, 10.0,
              {NodeOf(1, "render-01", {{.passes = 1, .seconds = 10.0}}),
               NodeOf(2, "render-02", {{.passes = 1, .seconds = 10.0}}),
               NodeOf(3, "render-03", {{.passes = 1, .seconds = 10.0}})})};
  const ClusterMap map = ClusterMapOf(frames);
  EXPECT_EQ(map.passes, 3U);
  ASSERT_EQ(map.render_nodes.size(), 3U);
  EXPECT_EQ(map.render_nodes.at(0).percent, 34U);
  EXPECT_EQ(map.render_nodes.at(1).percent, 33U);
  EXPECT_EQ(map.render_nodes.at(2).percent, 33U);
  EXPECT_EQ(SumOf(map.render_nodes,
                  [](const RenderNodeRow& row) { return row.percent; }),
            100U);
}

// A render node of 75% of the passes, its three devices rendering 4, 1
// and 1 of its 6 passes: 50%, 13% and 12% of the render, which add up to
// its 75%, and 67%, 17% and 16% of its own, which add up to 100%.
TEST(ClusterMapTest, EachRenderNodesDevicesPercentagesAddUpToItsOwn) {
  const std::vector<FrameReport> frames{
      FrameOf(0, 1001.0, 10.0,
              {NodeOf(1, "render-01",
                      {{.passes = 4, .seconds = 10.0},
                       {.passes = 1, .seconds = 10.0},
                       {.passes = 1, .seconds = 10.0}}),
               NodeOf(2, "render-02", {{.passes = 2, .seconds = 10.0}})})};
  const ClusterMap map = ClusterMapOf(frames);
  ASSERT_EQ(map.render_nodes.size(), 2U);
  const RenderNodeRow& node = map.render_nodes.at(0);
  EXPECT_EQ(node.percent, 75U);
  ASSERT_EQ(node.devices.size(), 3U);
  EXPECT_EQ(node.devices.at(0).percent_of_render, 50U);
  EXPECT_EQ(node.devices.at(1).percent_of_render, 13U);
  EXPECT_EQ(node.devices.at(2).percent_of_render, 12U);
  EXPECT_EQ(node.devices.at(0).percent_of_render_node, 67U);
  EXPECT_EQ(node.devices.at(1).percent_of_render_node, 17U);
  EXPECT_EQ(node.devices.at(2).percent_of_render_node, 16U);
  for (const RenderNodeRow& row : map.render_nodes) {
    EXPECT_EQ(
        SumOf(row.devices,
              [](const DeviceRow& device) { return device.percent_of_render; }),
        row.percent)
        << row.host;
    EXPECT_EQ(SumOf(row.devices,
                    [](const DeviceRow& device) {
                      return device.percent_of_render_node;
                    }),
              100U)
        << row.host;
  }
}

// Render node 1 renders frame 1001 with its two devices, 6 and 2 passes,
// then is lost in frame 1002 with 4 passes folded from its films and no
// figures of it: its 12 passes are those folded, split 9 and 3 as its
// figures of frame 1001 split them.
TEST(ClusterMapTest, ARenderNodeLostMidFrameKeepsThePassesFoldedFromItsFilms) {
  RenderNodeFrame lost = NodeOf(1, "render-01", {{}, {}});
  lost.figures.reset();
  lost.measures.passes = 4;
  lost.lost = RenderNodeFrame::Lost::kYes;
  lost.gone = "its connection closed";
  const std::vector<FrameReport> frames{
      FrameOf(0, 1001.0, 10.0,
              {NodeOf(1, "render-01",
                      {{.passes = 6, .seconds = 10.0},
                       {.passes = 2, .seconds = 10.0}}),
               NodeOf(2, "render-02", {{.passes = 8, .seconds = 10.0}})}),
      FrameOf(
          1, 1002.0, 10.0,
          {lost, NodeOf(2, "render-02", {{.passes = 12, .seconds = 10.0}})}),
  };
  const ClusterMap map = ClusterMapOf(frames);
  EXPECT_EQ(map.passes, 32U);
  ASSERT_EQ(map.render_nodes.size(), 2U);
  const RenderNodeRow& node = map.render_nodes.at(0);
  EXPECT_EQ(node.lost, RenderNodeRow::Lost::kYes);
  EXPECT_EQ(node.passes, 12U);
  EXPECT_EQ(node.percent, 38U);
  EXPECT_EQ(map.render_nodes.at(1).passes, 20U);
  EXPECT_EQ(map.render_nodes.at(1).percent, 62U);
  EXPECT_EQ(map.render_nodes.at(1).lost, RenderNodeRow::Lost::kNo);
  ASSERT_EQ(node.devices.size(), 2U);
  EXPECT_EQ(node.devices.at(0).passes, 9U);
  EXPECT_EQ(node.devices.at(1).passes, 3U);
  EXPECT_EQ(node.devices.at(0).percent_of_render_node, 75U);
  EXPECT_EQ(node.devices.at(1).percent_of_render_node, 25U);
  EXPECT_EQ(node.devices.at(0).percent_of_render +
                node.devices.at(1).percent_of_render,
            node.percent);
}

// Over two frames: render node 1's one device waits 1 s within the product
// and 2 s after it in the first frame, 11 s in it, then 1 s of 13 s: 4 s
// of the 24 s it took part in, its render node's too; both render 30
// passes in those 24 s.
TEST(ClusterMapTest, RatesAndWaitsAreOverTheTimeEachTookPart) {
  RenderNodeFrame first =
      NodeOf(1, "render-01", {{.passes = 10, .seconds = 9.0, .waiting = 1.0}},
             2.0, 1.0, 1000, 300);
  first.figures->devices.at(0).waiting = PhaseTime(3.0);
  const std::vector<FrameReport> frames{
      FrameOf(0, 1001.0, 10.0, {first}),
      FrameOf(1, 1002.0, 10.0,
              {NodeOf(1, "render-01",
                      {{.passes = 20, .seconds = 13.0, .waiting = 1.0}}, 4.0,
                      3.0, 2000, 200)}),
  };
  const ClusterMap map = ClusterMapOf(frames);
  ASSERT_EQ(map.render_nodes.size(), 1U);
  const RenderNodeRow& node = map.render_nodes.at(0);
  EXPECT_EQ(node.render, PhaseTime(24.0));
  ASSERT_TRUE(node.Rate().has_value());
  EXPECT_DOUBLE_EQ(*node.Rate(), 1.25);
  EXPECT_EQ(node.sync, PhaseTime(3.0));
  EXPECT_EQ(node.commit, PhaseTime(2.0));
  EXPECT_EQ(node.peak_rss_bytes, 2000U);
  EXPECT_EQ(node.largest_held_bytes, 300U);
  ASSERT_EQ(node.devices.size(), 1U);
  const DeviceRow& device = node.devices.at(0);
  EXPECT_EQ(device.name, "cpu0");
  EXPECT_EQ(device.kind, DeviceKind::kCpu);
  EXPECT_EQ(device.passes, 30U);
  EXPECT_EQ(device.time, PhaseTime(24.0));
  EXPECT_EQ(device.waiting, PhaseTime(4.0));
  EXPECT_EQ(device.WaitingPercent(), 17U);
  ASSERT_TRUE(device.Rate().has_value());
  EXPECT_DOUBLE_EQ(*device.Rate(), 1.25);
  EXPECT_EQ(node.Waiting(), PhaseTime(4.0));
  EXPECT_EQ(node.WaitingPercent(), 17U);
}

// A render node one of whose two devices the frame 1002 did not fit.
TEST(ClusterMapTest, NamesTheFramesInWhichADeviceSatOut) {
  RenderNodeFrame tight =
      NodeOf(1, "render-01", {{.passes = 4, .seconds = 10.0}, {}});
  tight.fit = 1;
  tight.figures->devices.at(1).fit = render::CommitFit::kSatOut;
  tight.figures->devices.at(1).products.clear();
  const std::vector<FrameReport> frames{
      FrameOf(0, 1001.0, 10.0,
              {NodeOf(1, "render-01",
                      {{.passes = 2, .seconds = 10.0},
                       {.passes = 2, .seconds = 10.0}})}),
      FrameOf(1, 1002.0, 10.0, {tight}),
  };
  const ClusterMap map = ClusterMapOf(frames);
  ASSERT_EQ(map.render_nodes.size(), 1U);
  EXPECT_EQ(map.render_nodes.at(0).sat_out,
            (std::vector<std::optional<double>>{1002.0}));
}

// The map's lines: a heading, then each render node, its devices under
// it.
TEST(ClusterMapTest, ItsLinesShowEachRenderNodeAndItsDevicesUnderIt) {
  RenderNodeFrame lost =
      NodeOf(2, "render-02", {{.passes = 1, .seconds = 10.0}});
  lost.lost = RenderNodeFrame::Lost::kYes;
  const std::vector<FrameReport> frames{FrameOf(
      0, 1001.0, 10.0,
      {NodeOf(1, "render-01",
              {{.passes = 2, .seconds = 10.0, .waiting = 1.0},
               {.passes = 1, .seconds = 10.0}},
              2.0, 0.5, std::uint64_t{3} << 30U, std::uint64_t{1} << 30U),
       lost})};
  const std::string text = ClusterMapText(ClusterMapOf(frames));
  EXPECT_EQ(text.rfind("Cluster map: 4 passes on 2 render nodes\n", 0), 0U)
      << text;
  EXPECT_NE(text.find("\n  render node 1 (render-01), 2 devices: 3 passes "
                      "(75%), 0.3 passes/s; "),
            std::string::npos)
      << text;
  EXPECT_NE(text.find("; per frame sync 2.00 s, commit 500 ms; peak RSS "
                      "3.0 GiB, 1.0 GiB at most on a device; waiting 1.00 s "
                      "(5%)"),
            std::string::npos)
      << text;
  EXPECT_NE(text.find("\n    cpu0 (cpu): 2 passes (50% of the render, 67% of "
                      "render node 1), 0.2 passes/s; waiting 1.00 s (10%)"),
            std::string::npos)
      << text;
  EXPECT_NE(text.find("\n  render node 2 (render-02), 1 device: 1 pass (25%)"),
            std::string::npos)
      << text;
  EXPECT_NE(text.find("; lost\n"), std::string::npos) << text;
  EXPECT_EQ(text.back(), '\n') << text;
}

// A run of a frame of 3 passes, with two render nodes played by hand.
class ClusterMapRunTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// Render node 1, of 2 devices, sends a film of 1 pass of its block of 2,
// then is lost mid-frame; render node 2 renders the other 2. The map keeps
// render node 1's pass, folded from its film, and its 33%, without a
// split between its devices, of which it sent no figures.
TEST_F(ClusterMapRunTest, ARenderNodeLostMidFrameKeepsThePassesOfItsFilms) {
  CoordinatorRun run(3, 1, std::chrono::milliseconds(1000));
  FakeRenderNode lost(run.network(), 2, 0, "render-01");
  FakeRenderNode other(run.network(), 1, 0, "render-02");
  ASSERT_TRUE(lost.Join().has_value());
  ASSERT_EQ(lost.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(lost.Ask(0), (Passes{0, 2}));
  EXPECT_EQ(other.Ask(0), (Passes{2, 3}));
  lost.SendFilm(0, 0, 1);
  lost.Vanish();
  other.SendFilm(0, 2, 3);
  EXPECT_EQ(other.Ask(0), (Passes{1, 2}));
  other.SendFilm(0, 1, 2);
  EXPECT_TRUE(other.NextBlock().IsEmpty());
  EXPECT_EQ(other.Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  const ClusterMap map = ClusterMapOf(figures->frames);
  EXPECT_EQ(map.passes, 3U);
  ASSERT_EQ(map.render_nodes.size(), 2U);
  const RenderNodeRow& gone = map.render_nodes.at(0);
  EXPECT_EQ(gone.host, "render-01");
  EXPECT_EQ(gone.lost, RenderNodeRow::Lost::kYes);
  EXPECT_EQ(gone.passes, 1U);
  EXPECT_EQ(gone.percent, 33U);
  EXPECT_EQ(gone.devices.size(), 2U);
  const RenderNodeRow& stayed = map.render_nodes.at(1);
  EXPECT_EQ(stayed.lost, RenderNodeRow::Lost::kNo);
  EXPECT_EQ(stayed.passes, 2U);
  EXPECT_EQ(stayed.percent, 67U);
}

// The coordinator logs the map once, at info, after the frame's summary.
TEST_F(ClusterMapRunTest, TheMapIsLoggedOnceAfterTheSummary) {
  testing::internal::CaptureStderr();
  CoordinatorRun run(2, 1, std::chrono::milliseconds(1000));
  FakeRenderNode node(run.network(), 1, 0, "render-01");
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);
  std::uint32_t folded = 0;
  while (folded < 2) {
    const Passes block = node.Ask(0);
    ASSERT_LT(block.first, block.second);
    node.SendFilm(0, block.first, block.second);
    folded += block.second - block.first;
  }
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  const std::string logged = testing::internal::GetCapturedStderr();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  const std::size_t map =
      logged.find("\nCluster map: 2 passes on 1 render node\n");
  ASSERT_NE(map, std::string::npos) << logged;
  EXPECT_EQ(logged.find("Cluster map:", map + 2), std::string::npos) << logged;
  const std::size_t summary = logged.find("Frame 1: 2 passes");
  ASSERT_NE(summary, std::string::npos) << logged;
  EXPECT_LT(summary, map) << logged;
  EXPECT_NE(logged.find("\n  render node 1 (render-01), 1 device: 2 passes "
                        "(100%)",
                        map),
            std::string::npos)
      << logged;
}

}  // namespace
}  // namespace umbra::coordinator
