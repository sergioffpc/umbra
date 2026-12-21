// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the cluster map (include/umbra/coordinator/run/cluster_map.h). The
// first tests build frames' reports by hand, and check these properties:
//
// 1. The render nodes' percentages of the render's passes add up to 100%.
// 2. The percentages of each render node's devices add up to the render
//    node's own.
// 3. A render node lost mid-frame keeps the passes folded from its partial
//    films. The map splits them between its devices as its earlier figures
//    split them.
// 4. The rates, the waits, the means and the frames a device sits out are
//    right.
// 5. The map's lines show each render node and its devices.
//
// The later tests run a coordinator node against render nodes the test plays by
// hand (tests/coordinator/run/fake_render_node.h). They check two properties:
//
// a. A render node lost mid-frame keeps in the map the passes folded from
//    its partial films.
// b. The coordinator node logs the map once, after the last frame's summary
//    line.

#include "umbra/coordinator/run/cluster_map.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <numeric>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "diagnostics_capture.h"
#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "umbra/network/transport/message.h"

namespace umbra::coordinator::run {
namespace {

using base::quantity::Bytes;
using base::quantity::Fraction;
using base::quantity::FromHundredths;
using contract::metric::DeviceKind;
using contract::metric::PhaseTime;
using ::umbra::coordinator::run::scripted::CoordinatorNodeRun;
using ::umbra::coordinator::run::scripted::FakeRenderNode;
using ::umbra::coordinator::run::scripted::Passes;
using ::umbra::network::transport::MessageKind;
using ::umbra::render::frontend::session::StageRender;

// What one device does in a frame. The fields hold its passes, its time
// rendering the frame's one product, and its waits within that time, all
// in seconds but the passes.
struct Did {
  std::uint32_t passes = 0;
  double seconds = 0.0;
  double waiting = 0.0;
};

// Returns the entry of render node `number` on host `host`. The render
// node's devices are CPUs, named in the order of `did`, and each does what
// its entry of `did` says. Every device fits the frame. The passes folded
// from the render node's partial films are the sum of its devices' passes.
//
// The sync takes `sync` seconds and the commit `commit` seconds. The peak
// RSS is `rss` bytes, and each device holds `held` bytes.
RenderNodeFrame NodeOf(std::uint32_t number, std::string host,
                       const std::vector<Did>& did, double sync = 1.0,
                       double commit = 0.5, Bytes rss = Bytes(),
                       Bytes held = Bytes()) {
  RenderNodeFrame node;
  node.number = base::identity::RenderNodeId{number};
  node.host = base::identity::HostName(std::move(host));
  node.fit = static_cast<std::uint32_t>(did.size());
  network::protocol::RenderNodeFigures figures;
  figures.sync.time = PhaseTime(sync);
  figures.commit = PhaseTime(commit);
  figures.peak_rss_bytes = rss;
  for (std::size_t index = 0; index < did.size(); ++index) {
    const Did& one = did.at(index);
    const std::string name = contract::metric::DeviceName(
        base::identity::NumaNode{static_cast<std::int32_t>(index)});
    node.devices.push_back(
        {.name = name, .kind = DeviceKind::kCpu, .memory_bytes = Bytes()});
    contract::metric::CommitFigures device_commit;
    device_commit.held_bytes = held;
    figures.devices.push_back({
        .name = name,
        .fit = contract::metric::CommitFit::kFits,
        .commit = device_commit,
        .products = {{.passes = base::quantity::PassCount(one.passes),
                      .batches = base::quantity::BatchCount(1),
                      .batch_time = PhaseTime(one.seconds - one.waiting),
                      .time = PhaseTime(one.seconds),
                      .waiting = PhaseTime(one.waiting),
                      .dropped_samples = base::quantity::SampleTotal(0),
                      .rays = {}}},
        .waiting = PhaseTime(one.waiting),
    });
    node.measures.passes += base::quantity::PassTotal(one.passes);
  }
  node.figures = std::move(figures);
  return node;
}

// Returns the report of frame `frame` at time code `time_code`. The render
// nodes `nodes` render it in `seconds`.
FrameReport FrameOf(std::uint32_t frame, base::quantity::TimeCode time_code,
                    double seconds, std::vector<RenderNodeFrame> nodes) {
  FrameReport report;
  report.frame = base::quantity::FrameIndex(frame);
  report.time_code = time_code;
  report.render = PhaseTime(seconds);
  report.render_nodes = std::move(nodes);
  return report;
}

// Returns the whole hundredths of `share`. The map holds its shares of
// the passes in whole hundredths.
std::uint64_t WholeHundredthsOf(Fraction share) {
  return static_cast<std::uint64_t>(std::lround(
      static_cast<double>(share.Value()) * base::quantity::kHundredths));
}

// Returns the sum, in hundredths, of the shares that `share` reads from
// each of `rows`.
template <typename Rows, typename Share>
std::uint64_t SumOf(const Rows& rows, Share share) {
  return std::accumulate(rows.begin(), rows.end(), std::uint64_t{0},
                         [&](std::uint64_t sum, const auto& row) {
                           return sum + WholeHundredthsOf(share(row));
                         });
}

// The render nodes' percentages add up to 100%. Three render nodes of a
// pass each get 34%, 33% and 33%, not 33% three times.
TEST(ClusterMapTest, TheRenderNodesPercentagesAddUpTo100) {
  const std::vector<FrameReport> frames{
      FrameOf(0, base::quantity::TimeCode(1001.0), 10.0,
              {NodeOf(1, "render-01", {{.passes = 1, .seconds = 10.0}}),
               NodeOf(2, "render-02", {{.passes = 1, .seconds = 10.0}}),
               NodeOf(3, "render-03", {{.passes = 1, .seconds = 10.0}})})};
  const ClusterMap map = ClusterMapOf(frames);
  EXPECT_EQ(map.passes.Value(), 3U);
  ASSERT_EQ(map.render_nodes.size(), 3U);
  EXPECT_EQ(map.render_nodes.at(0).share, FromHundredths(34));
  EXPECT_EQ(map.render_nodes.at(1).share, FromHundredths(33));
  EXPECT_EQ(map.render_nodes.at(2).share, FromHundredths(33));
  EXPECT_EQ(SumOf(map.render_nodes,
                  [](const RenderNodeRow& row) { return row.share; }),
            100U);
}

// Each render node's devices' percentages add up to the render node's own.
// A render node renders 75% of the passes. Its three devices render 4, 1
// and 1 of its 6 passes. They get 50%, 13% and 12% of the render, which add
// up to 75%.
TEST(ClusterMapTest, EachRenderNodesDevicesPercentagesAddUpToItsOwn) {
  const std::vector<FrameReport> frames{
      FrameOf(0, base::quantity::TimeCode(1001.0), 10.0,
              {NodeOf(1, "render-01",
                      {{.passes = 4, .seconds = 10.0},
                       {.passes = 1, .seconds = 10.0},
                       {.passes = 1, .seconds = 10.0}}),
               NodeOf(2, "render-02", {{.passes = 2, .seconds = 10.0}})})};
  const ClusterMap map = ClusterMapOf(frames);
  ASSERT_EQ(map.render_nodes.size(), 2U);
  const RenderNodeRow& node = map.render_nodes.at(0);
  EXPECT_EQ(node.share, FromHundredths(75));
  ASSERT_EQ(node.devices.size(), 3U);
  EXPECT_EQ(node.devices.at(0).share_of_render, FromHundredths(50));
  EXPECT_EQ(node.devices.at(1).share_of_render, FromHundredths(13));
  EXPECT_EQ(node.devices.at(2).share_of_render, FromHundredths(12));
  for (const RenderNodeRow& row : map.render_nodes) {
    EXPECT_EQ(
        SumOf(row.devices,
              [](const DeviceRow& device) { return device.share_of_render; }),
        WholeHundredthsOf(row.share))
        << row.host.Text();
  }
}

// A render node lost mid-frame keeps the passes folded from its partial
// films. Render node 1 renders 6 and 2 passes of frame 1001 on its two
// devices. Then it is lost in frame 1002, with 4 passes folded and no
// figures. Its 12 passes split 9 and 3, as its figures of frame 1001
// split them.
TEST(ClusterMapTest, ARenderNodeLostMidFrameKeepsThePassesFoldedFromItsFilms) {
  RenderNodeFrame lost = NodeOf(1, "render-01", {{}, {}});
  lost.figures.reset();
  lost.measures.passes = base::quantity::PassTotal(4);
  lost.lost = RenderNodeFrame::Lost::kYes;
  lost.gone = "its connection closed";
  const std::vector<FrameReport> frames{
      FrameOf(0, base::quantity::TimeCode(1001.0), 10.0,
              {NodeOf(1, "render-01",
                      {{.passes = 6, .seconds = 10.0},
                       {.passes = 2, .seconds = 10.0}}),
               NodeOf(2, "render-02", {{.passes = 8, .seconds = 10.0}})}),
      FrameOf(
          1, base::quantity::TimeCode(1002.0), 10.0,
          {lost, NodeOf(2, "render-02", {{.passes = 12, .seconds = 10.0}})}),
  };
  const ClusterMap map = ClusterMapOf(frames);
  EXPECT_EQ(map.passes.Value(), 32U);
  ASSERT_EQ(map.render_nodes.size(), 2U);
  const RenderNodeRow& node = map.render_nodes.at(0);
  EXPECT_EQ(node.lost, RenderNodeRow::Lost::kYes);
  EXPECT_EQ(node.passes.Value(), 12U);
  EXPECT_EQ(node.share, FromHundredths(38));
  EXPECT_EQ(map.render_nodes.at(1).passes.Value(), 20U);
  EXPECT_EQ(map.render_nodes.at(1).share, FromHundredths(62));
  EXPECT_EQ(map.render_nodes.at(1).lost, RenderNodeRow::Lost::kNo);
  ASSERT_EQ(node.devices.size(), 2U);
  EXPECT_EQ(node.devices.at(0).passes.Value(), 9U);
  EXPECT_EQ(node.devices.at(1).passes.Value(), 3U);
  EXPECT_EQ(WholeHundredthsOf(node.devices.at(0).share_of_render) +
                WholeHundredthsOf(node.devices.at(1).share_of_render),
            WholeHundredthsOf(node.share));
}

// Rates and waits are over the time each device and render node takes
// part. Render node 1 has one device, over two frames:
//
// 1. In the first frame, the device takes part for 11 s. It waits 1 s
//    within the product and 2 s after it.
// 2. In the second frame, the device waits 1 s of 13 s.
//
// So the device waits 4 s of the 24 s it takes part in, and so does its
// render node. Both render 30 passes in those 24 s, at 1.25 passes a
// second.
TEST(ClusterMapTest, RatesAndWaitsAreOverTheTimeEachTookPart) {
  RenderNodeFrame first =
      NodeOf(1, "render-01", {{.passes = 10, .seconds = 9.0, .waiting = 1.0}},
             2.0, 1.0, Bytes(1000), Bytes(300));
  first.figures->devices.at(0).waiting = PhaseTime(3.0);
  const std::vector<FrameReport> frames{
      FrameOf(0, base::quantity::TimeCode(1001.0), 10.0, {first}),
      FrameOf(1, base::quantity::TimeCode(1002.0), 10.0,
              {NodeOf(1, "render-01",
                      {{.passes = 20, .seconds = 13.0, .waiting = 1.0}}, 4.0,
                      3.0, Bytes(2000), Bytes(200))}),
  };
  const ClusterMap map = ClusterMapOf(frames);
  ASSERT_EQ(map.render_nodes.size(), 1U);
  const RenderNodeRow& node = map.render_nodes.at(0);
  EXPECT_EQ(node.render, PhaseTime(24.0));
  ASSERT_TRUE(node.Rate().has_value());
  EXPECT_DOUBLE_EQ(*node.Rate(), 1.25);
  EXPECT_EQ(node.sync, PhaseTime(3.0));
  EXPECT_EQ(node.commit, PhaseTime(2.0));
  EXPECT_EQ(node.peak_rss_bytes, Bytes(2000));
  EXPECT_EQ(node.largest_held_bytes, Bytes(300));
  ASSERT_EQ(node.devices.size(), 1U);
  const DeviceRow& device = node.devices.at(0);
  EXPECT_EQ(device.name, "cpu0");
  EXPECT_EQ(device.kind, DeviceKind::kCpu);
  EXPECT_EQ(device.passes.Value(), 30U);
  EXPECT_EQ(device.time, PhaseTime(24.0));
  EXPECT_EQ(device.waiting, PhaseTime(4.0));
  EXPECT_EQ(std::format("{:.0}", device.WaitingShare()), "17%");
  ASSERT_TRUE(device.Rate().has_value());
  EXPECT_DOUBLE_EQ(*device.Rate(), 1.25);
  EXPECT_EQ(node.Waiting(), PhaseTime(4.0));
  EXPECT_EQ(std::format("{:.0}", node.WaitingShare()), "17%");
}

// The map names the frames a device sits out. One of a render node's two
// devices does not fit frame 1002.
TEST(ClusterMapTest, NamesTheFramesInWhichADeviceSatOut) {
  RenderNodeFrame tight =
      NodeOf(1, "render-01", {{.passes = 4, .seconds = 10.0}, {}});
  tight.fit = 1;
  tight.figures->devices.at(1).fit = contract::metric::CommitFit::kSatOut;
  tight.figures->devices.at(1).products.clear();
  const std::vector<FrameReport> frames{
      FrameOf(0, base::quantity::TimeCode(1001.0), 10.0,
              {NodeOf(1, "render-01",
                      {{.passes = 2, .seconds = 10.0},
                       {.passes = 2, .seconds = 10.0}})}),
      FrameOf(1, base::quantity::TimeCode(1002.0), 10.0, {tight}),
  };
  const ClusterMap map = ClusterMapOf(frames);
  ASSERT_EQ(map.render_nodes.size(), 1U);
  EXPECT_EQ(map.render_nodes.at(0).sat_out,
            (std::vector<std::optional<base::quantity::TimeCode>>{
                base::quantity::TimeCode(1002.0)}));
}

// The map's lines start with a heading. Then each render node has a
// heading, with its figures and its devices under it.
TEST(ClusterMapTest, ItsLinesShowEachRenderNodeAndItsDevicesUnderIt) {
  RenderNodeFrame lost =
      NodeOf(2, "render-02", {{.passes = 1, .seconds = 10.0}});
  lost.lost = RenderNodeFrame::Lost::kYes;
  const std::vector<FrameReport> frames{FrameOf(
      0, base::quantity::TimeCode(1001.0), 10.0,
      {NodeOf(1, "render-01",
              {{.passes = 2, .seconds = 10.0, .waiting = 1.0},
               {.passes = 1, .seconds = 10.0}},
              2.0, 0.5, 3U * base::quantity::kGiB, base::quantity::kGiB),
       lost})};
  const std::string text = ClusterMapText(ClusterMapOf(frames));
  EXPECT_EQ(text.rfind("Cluster map: 4 passes on 2 render nodes\n", 0), 0U)
      << text;
  EXPECT_NE(text.find("\n  render node 1 (render-01), 2 devices\n"
                      "    passes: 3 (75%), 0.3 passes/s\n"
                      "    per frame: sync 2.00 s, commit 500 ms\n"
                      "    peak RSS: 3 GiB, 1 GiB at most on a device\n"
                      "    waiting: 1.00 s (5%)\n"
                      "    cpu0 (cpu): 2 passes (50%), 0.2 passes/s, waiting "
                      "1.00 s (10%)\n"),
            std::string::npos)
      << text;
  EXPECT_NE(text.find("\n  render node 2 (render-02), 1 device, lost\n"
                      "    passes: 1 (25%)"),
            std::string::npos)
      << text;
  EXPECT_EQ(text.back(), '\n') << text;
}

// Runs a coordinator node against render nodes played by hand.
class ClusterMapRunTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// A render node lost mid-frame keeps in the map the passes of its partial
// films. Render node 1 has 2 devices. It sends a partial film of 1 pass of
// its block of 2, then is lost mid-frame. Render node 2 renders the other 2
// passes.
//
// The map keeps render node 1's folded pass, and its 33%. The map does not
// split that pass between the devices. Render node 1 sent no figures of
// them.
TEST_F(ClusterMapRunTest, ARenderNodeLostMidFrameKeepsThePassesOfItsFilms) {
  CoordinatorNodeRun run(3, 1);
  FakeRenderNode lost(run, 2, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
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
  EXPECT_EQ(map.passes.Value(), 3U);
  ASSERT_EQ(map.render_nodes.size(), 2U);
  const RenderNodeRow& gone = map.render_nodes.at(0);
  EXPECT_EQ(gone.host, base::identity::HostName("render-01"));
  EXPECT_EQ(gone.lost, RenderNodeRow::Lost::kYes);
  EXPECT_EQ(gone.passes.Value(), 1U);
  EXPECT_EQ(gone.share, FromHundredths(33));
  EXPECT_EQ(gone.devices.size(), 2U);
  const RenderNodeRow& stayed = map.render_nodes.at(1);
  EXPECT_EQ(stayed.lost, RenderNodeRow::Lost::kNo);
  EXPECT_EQ(stayed.passes.Value(), 2U);
  EXPECT_EQ(stayed.share, FromHundredths(67));
}

// The coordinator node logs the map once, at info, after the frame's summary.
TEST_F(ClusterMapRunTest, TheMapIsLoggedOnceAfterTheSummary) {
  const base::diagnostic::testing::LogCapture capture;
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode node(run, 1, 0, "render-01");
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
  const std::string logged = capture.Text();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  const std::size_t map =
      logged.find("\nCluster map: 2 passes on 1 render node\n");
  ASSERT_NE(map, std::string::npos) << logged;
  EXPECT_EQ(logged.find("Cluster map:", map + 2), std::string::npos) << logged;
  const std::size_t summary = logged.find("Frame 1: 2 passes");
  ASSERT_NE(summary, std::string::npos) << logged;
  EXPECT_LT(summary, map) << logged;
  EXPECT_NE(logged.find("\n  render node 1 (render-01), 1 device\n"
                        "    passes: 2 (100%)",
                        map),
            std::string::npos)
      << logged;
}

}  // namespace
}  // namespace umbra::coordinator::run
