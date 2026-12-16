// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how the coordinator sums up a frame
// (include/umbra/coordinator/frame_report.h), from reports built by hand:
// the hints it reads from the coordinator's own figures, from each render
// node's and from the frame's passes, each naming what it is about; the
// summary line; and the line of the report, whose render nodes' entries
// hold their raw figures device by device.

#include "umbra/coordinator/frame_report.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "umbra/device/device.h"
#include "umbra/ext/json/json.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node_figures.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/hints.h"

namespace umbra::coordinator {
namespace {

using render::PhaseTime;

// A KiB.
constexpr std::uint64_t kKiB = 1024;

// Render node `number`, of host `host` and `devices` CPU devices, every one
// of which fit the frame and rendered `passes` passes of its one product
// in 30 s, with the figures it sent: a healthy machine, its sync taking
// `sync`.
RenderNodeFrame NodeOf(std::uint32_t number, std::string host,
                       std::uint32_t devices, std::uint32_t passes,
                       PhaseTime sync) {
  RenderNodeFrame node;
  node.number = number;
  node.host = std::move(host);
  node.fit = devices;
  remote::RenderNodeFigures figures;
  figures.sync.time = sync;
  figures.commit = PhaseTime(0.5);
  figures.time = PhaseTime(32.0);
  figures.peak_rss_bytes = std::uint64_t{2} << 30U;
  figures.system.cpus = 32;
  for (std::uint32_t index = 0; index < devices; ++index) {
    const std::string name =
        device::DeviceName(device::DeviceKind::kCpu, static_cast<int>(index));
    node.devices.push_back(
        {.name = name, .kind = device::DeviceKind::kCpu, .memory_bytes = 0});
    figures.devices.push_back({
        .name = name,
        .fit = render::CommitFit::kFits,
        .commit = {},
        .products = {{.passes = passes,
                      .batches = 4,
                      .batch_time = PhaseTime(7.25),
                      .time = PhaseTime(30.0),
                      .waiting = PhaseTime(1.0)}},
        .waiting = PhaseTime(1.5),
    });
  }
  node.measures.passes = passes * devices;
  node.measures.films = 3;
  node.measures.received_bytes = 3 * 64 * kKiB;
  node.measures.rate = static_cast<double>(passes * devices) / 30.0;
  node.measures.film_interval_seconds = 12.0;
  node.measures.film_seconds = 0.25;
  node.measures.film_fold_seconds = 0.05;
  node.figures = figures;
  return node;
}

// A frame of one product of `samples` samples per pixel, rendered in 30 s
// by `nodes`, on a healthy coordinator.
FrameReport ReportOf(std::uint32_t samples,
                     std::vector<RenderNodeFrame> nodes) {
  FrameReport report;
  report.frame = 0;
  report.time_code = 1001.0;
  report.render = PhaseTime(30.0);
  report.time = PhaseTime(31.0);
  report.end = PhaseTime(40.0);
  report.products.push_back({.file = "beauty.exr",
                             .pixels = 4,
                             .samples_per_pixel = samples,
                             .films = 6,
                             .denoise = std::nullopt,
                             .write = {}});
  report.render_nodes = std::move(nodes);
  report.peak_rss_bytes = std::uint64_t{1} << 30U;
  report.system.cpus = 8;
  report.product_file_systems = {""};
  return report;
}

TEST(FrameReportTest, AHealthyFrameFiresNoHint) {
  const FrameReport report =
      ReportOf(64, {NodeOf(1, "render-01", 2, 16, PhaseTime(2.0)),
                    NodeOf(2, "render-02", 2, 16, PhaseTime(3.0))});
  EXPECT_TRUE(ReportHints(report).empty());
}

// One pass per pixel for 4 devices: 3 had nothing to render.
TEST(FrameReportTest, FewerPassesThanDevicesThatFitFireTooFewPasses) {
  const FrameReport report =
      ReportOf(1, {NodeOf(1, "render-01", 2, 1, PhaseTime(2.0)),
                   NodeOf(2, "render-02", 2, 0, PhaseTime(3.0))});
  const std::vector<render::Hint> hints = ReportHints(report);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.front().rule, "too-few-passes");
  ASSERT_EQ(hints.front().figures.size(), 3U);
  EXPECT_EQ(hints.front().figures.at(0).value, 1.0);
  EXPECT_EQ(hints.front().figures.at(1).value, 4.0);
  EXPECT_EQ(hints.front().figures.at(2).value, 3.0);
}

// A render node whose kCommitted came after the frame's last pass: its
// devices count from its own figures, and the hint still fires.
TEST(FrameReportTest, ARenderNodeStillCommittingCountsItsDevicesThatFit) {
  RenderNodeFrame late = NodeOf(2, "render-02", 1, 0, PhaseTime(3.0));
  late.fit = std::nullopt;
  const FrameReport report =
      ReportOf(1, {NodeOf(1, "render-01", 1, 1, PhaseTime(2.0)), late});
  const std::vector<render::Hint> hints = ReportHints(report);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.front().rule, "too-few-passes");
  ASSERT_EQ(hints.front().figures.size(), 3U);
  EXPECT_EQ(hints.front().figures.at(1).value, 2.0);
}

// A render node whose devices waited for its films a tenth of their
// render, on a connection the coordinator's kernel caps: network-buffer,
// about it.
TEST(FrameReportTest, DevicesWaitingOnTheirFilmsOverACappedBufferFire) {
  RenderNodeFrame slow = NodeOf(2, "render-02", 2, 16, PhaseTime(3.0));
  slow.figures->film_wait = PhaseTime(9.0);
  slow.measures.receive_buffer_ceiling = 208 * kKiB;
  const FrameReport report =
      ReportOf(64, {NodeOf(1, "render-01", 2, 16, PhaseTime(2.0)), slow});
  const std::vector<render::Hint> hints = ReportHints(report);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.front().rule, "network-buffer");
  EXPECT_EQ(hints.front().render_node, "render-02");
}

// A render node's machine at its container's memory limit: memory-limit,
// about it.
TEST(FrameReportTest, ARenderNodesMemoryLimitFiresAboutIt) {
  RenderNodeFrame tight = NodeOf(1, "render-01", 1, 64, PhaseTime(2.0));
  tight.figures->system.memory_limit = std::uint64_t{2} << 30U;
  tight.figures->system.memory_limit_reached = 3;
  tight.figures->system.major_faults = 5000;
  const std::vector<render::Hint> hints = ReportHints(ReportOf(64, {tight}));
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.front().rule, "memory-limit");
  EXPECT_EQ(hints.front().render_node, "render-01");
}

TEST(FrameReportTest, TheSummaryNamesTheSlowestSyncAndTheRenderNodesLost) {
  RenderNodeFrame lost = NodeOf(3, "render-03", 1, 4, PhaseTime(0.0));
  lost.figures.reset();
  lost.lost = RenderNodeFrame::Lost::kYes;
  lost.gone = "its connection closed";
  const FrameReport report =
      ReportOf(36, {NodeOf(1, "render-01", 2, 8, PhaseTime(2.0)),
                    NodeOf(2, "render-02", 1, 16, PhaseTime(3.5)), lost});
  const std::string line = SummaryLine(report);
  EXPECT_NE(line.find("Frame 1001: 36 passes on 3 render nodes"),
            std::string::npos)
      << line;
  EXPECT_NE(line.find("3 devices"), std::string::npos) << line;
  EXPECT_NE(line.find("\n  slowest sync: 3.50 s, render node 2 (render-02)"),
            std::string::npos)
      << line;
  EXPECT_NE(line.find("\n  lost: render node 3 (render-03)"), std::string::npos)
      << line;
}

// The line holds the frame's figures, then one entry per render node,
// each device's passes, batches and time waiting for work in it.
TEST(FrameReportTest, TheLineHoldsEachDevicesPassesAndWaiting) {
  const FrameReport report =
      ReportOf(64, {NodeOf(1, "render-01", 2, 16, PhaseTime(2.0))});
  const auto line = ext::json::Serialize(FrameLineOf(report));
  ASSERT_TRUE(line.has_value());
  EXPECT_EQ(line->rfind(R"({"frame":1001,)", 0), 0U) << *line;
  EXPECT_NE(line->find(R"("render_nodes":[{"number":1,"host":"render-01",)"),
            std::string::npos)
      << *line;
  EXPECT_NE(line->find(R"({"name":"cpu1","kind":"cpu","fit":"fits",)"),
            std::string::npos)
      << *line;
  EXPECT_NE(line->find(R"("passes":16,"products":[{"passes":16,"batches":4,)"
                       R"("batch_seconds":7.25,"seconds":30)"),
            std::string::npos)
      << *line;
  EXPECT_NE(line->find(R"("waiting_seconds":1.5})"), std::string::npos)
      << *line;
  EXPECT_NE(line->find(R"("film_interval_seconds":12.0,"film_seconds":0.25,)"),
            std::string::npos)
      << *line;
  EXPECT_EQ(line->find("hints"), std::string::npos) << *line;
}

// A render node whose T was held at the longest fires film-interval, its
// remedy a render farm in a run of several frames; one held at none fires
// none, as the healthy frame above shows.
TEST(FrameReportTest, AFilmIntervalHeldAtTheLongestFires) {
  FrameReport report =
      ReportOf(64, {NodeOf(1, "render-01", 2, 16, PhaseTime(2.0))});
  report.run_frames = 24;
  report.render_nodes.front().measures.film_seconds = 2.0;
  report.render_nodes.front().measures.film_interval_held =
      FilmIntervalOf(PhaseTime(2.0), 4);
  const std::vector<render::Hint> hints = ReportHints(report);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.front().rule, "film-interval");
  EXPECT_EQ(hints.front().render_node, "render-01");
  EXPECT_TRUE(hints.front().remedy.contains("render farm"))
      << hints.front().remedy;
}

}  // namespace
}  // namespace umbra::coordinator
