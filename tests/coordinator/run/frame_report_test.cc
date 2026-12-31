// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how the coordinator node sums up a frame
// (include/umbra/coordinator/run/frame_report.h). Each test builds a frame's
// report by hand. It starts from a healthy frame, and changes the few figures
// that its case needs. The tests check three things:
//
// 1. The hints. A hint is advice on what slowed the frame down
//    (include/umbra/shared/metric/hints.h). Each hint names its rule, and the
//    render node or the device that it is about.
// 2. The summary line, and the warning of dropped samples, which the log shows.
// 3. The frame's line of the report, which is JSON. Each render node's entry
//    holds its figures, device by device.

#include "umbra/coordinator/run/frame_report.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/base/machine/file_system.h"
#include "umbra/base/machine/system_figures.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "umbra/shared/film/product_film.h"
#include "umbra/shared/metric/device_kind.h"
#include "umbra/shared/metric/frame_statistics.h"
#include "umbra/shared/metric/hints.h"
#include "umbra/shared/pass/learning.h"
#include "umbra/shared/pass/ray_counts.h"
#include "umbra/shared/product/image.h"

namespace umbra::coordinator::run {
namespace {

using base::quantity::kGiB;
using base::quantity::kKiB;
using shared::metric::PhaseTime;

// Returns a healthy render node's entry, with the figures it sent. The
// render node is number `number` on host `host`, with `devices` CPU devices.
// Each device fits the frame, and renders `passes` passes of the one
// product in 30 s. The render node's sync takes `sync`.
RenderNodeFrame NodeOf(std::uint32_t number, std::string host,
                       std::uint32_t devices, std::uint32_t passes,
                       PhaseTime sync) {
  RenderNodeFrame node;
  node.number = base::identity::RenderNodeId{number};
  node.host = base::identity::HostName(std::move(host));
  node.fit = devices;
  network::protocol::RenderNodeFigures figures;
  figures.sync.time = sync;
  figures.commit = PhaseTime(0.5);
  figures.time = PhaseTime(32.0);
  figures.peak_rss_bytes = 2U * kGiB;
  figures.rss_bytes = kGiB;
  figures.uncounted_bytes = 256U * base::quantity::kMiB;
  figures.system.cpus = base::machine::CpuCount(32);
  for (std::uint32_t index = 0; index < devices; ++index) {
    const std::string name = shared::metric::DeviceName(
        base::identity::NumaNode{static_cast<std::int32_t>(index)});
    node.devices.push_back({.name = name,
                            .kind = shared::metric::DeviceKind::kCpu,
                            .memory_bytes = base::quantity::Bytes()});
    figures.devices.push_back({
        .name = name,
        .fit = shared::metric::CommitFit::kFits,
        .commit = {},
        .products = {{.passes = base::quantity::PassCount(passes),
                      .batches = base::quantity::BatchCount(4),
                      .batch_time = PhaseTime(7.25),
                      .time = PhaseTime(30.0),
                      .waiting = PhaseTime(1.0),
                      .dropped_samples = base::quantity::SampleTotal(0),
                      .rays = {}}},
        .waiting = PhaseTime(1.5),
    });
  }
  node.measures.passes = base::quantity::PassTotal(passes * devices);
  node.measures.films = shared::film::PartialFilmCount(3);
  node.measures.received_bytes = 3U * 64U * kKiB;
  node.measures.rate = static_cast<double>(passes * devices) / 30.0;
  node.measures.film_interval = std::chrono::duration<double>(12.0);
  node.measures.film_cost = std::chrono::duration<double>(0.25);
  node.measures.folding_cost = std::chrono::duration<double>(0.05);
  node.figures = figures;
  return node;
}

// Returns the report of a frame of one product, at `samples` samples per
// pixel. The render nodes `nodes` render the frame in 30 s, on a healthy
// coordinator node.
FrameReport ReportOf(std::uint32_t samples,
                     std::vector<RenderNodeFrame> nodes) {
  FrameReport report;
  report.frame = base::quantity::FrameIndex(0);
  report.time_code = base::quantity::TimeCode(1001.0);
  report.render = PhaseTime(30.0);
  report.time = PhaseTime(31.0);
  report.end = PhaseTime(40.0);
  report.products.push_back(
      {.file = "beauty.exr",
       .pixels = base::quantity::PixelCount(4),
       .lit_pixels = base::quantity::PixelCount(3),
       .mean_luminance = 0.25,
       .samples_per_pixel = base::quantity::SampleCount(samples),
       .passes = base::quantity::PassCount(samples),
       .films = shared::film::PartialFilmCount(6),
       .write = {}});
  report.render_nodes = std::move(nodes);
  report.peak_rss_bytes = kGiB;
  report.system.cpus = base::machine::CpuCount(8);
  report.product_file_systems = {base::machine::FileSystem{}};
  return report;
}

// A healthy frame fires no hint. Its 64 passes keep all 4 devices busy, and no
// render node waits long or reaches a limit. The other tests change this frame,
// so the hint they get comes from their change alone.
TEST(FrameReportTest, AHealthyFrameFiresNoHint) {
  const FrameReport report =
      ReportOf(64, {NodeOf(1, "render-01", 2, 16, PhaseTime(2.0)),
                    NodeOf(2, "render-02", 2, 16, PhaseTime(3.0))});
  EXPECT_TRUE(ReportHints(report).empty());
}

// Fewer passes than devices fire too-few-passes. The frame has one pass for 4
// devices, so 3 of them render nothing. The hint's figures are those three
// numbers.
TEST(FrameReportTest, FewerPassesThanDevicesThatFitFireTooFewPasses) {
  const FrameReport report =
      ReportOf(1, {NodeOf(1, "render-01", 2, 1, PhaseTime(2.0)),
                   NodeOf(2, "render-02", 2, 0, PhaseTime(3.0))});
  const std::vector<shared::metric::Hint> hints = ReportHints(report);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.front().rule, "too-few-passes");
  ASSERT_EQ(hints.front().figures.size(), 3U);
  EXPECT_EQ(hints.front().figures.at(0).value, 1.0);
  EXPECT_EQ(hints.front().figures.at(1).value, 4.0);
  EXPECT_EQ(hints.front().figures.at(2).value, 3.0);
}

// The devices of a render node still committing count too. Its kCommitted
// message, which says how many of its devices fit, has not come by the frame's
// last pass. So the report counts them from the figures that the render node
// sends later. The frame has one pass for 2 devices, and the hint still fires.
TEST(FrameReportTest, ARenderNodeStillCommittingCountsItsDevicesThatFit) {
  RenderNodeFrame late = NodeOf(2, "render-02", 1, 0, PhaseTime(3.0));
  late.fit = std::nullopt;
  const FrameReport report =
      ReportOf(1, {NodeOf(1, "render-01", 1, 1, PhaseTime(2.0)), late});
  const std::vector<shared::metric::Hint> hints = ReportHints(report);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.front().rule, "too-few-passes");
  ASSERT_EQ(hints.front().figures.size(), 3U);
  EXPECT_EQ(hints.front().figures.at(1).value, 2.0);
}

// Devices that have no pass to render while their partial films go out fire
// network-buffer, when the coordinator node's kernel caps the connection's
// buffer. The hint is about their render node. The two devices render 60 s
// between them, and wait 9 s of those, more than the tenth from which the hint
// fires.
TEST(FrameReportTest, DevicesWaitingOnTheirFilmsOverACappedBufferFire) {
  RenderNodeFrame slow = NodeOf(2, "render-02", 2, 16, PhaseTime(3.0));
  slow.figures->film_wait = PhaseTime(9.0);
  slow.measures.receive_buffer_ceiling = 208U * kKiB;
  const FrameReport report =
      ReportOf(64, {NodeOf(1, "render-01", 2, 16, PhaseTime(2.0)), slow});
  const std::vector<shared::metric::Hint> hints = ReportHints(report);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.front().rule, "network-buffer");
  EXPECT_EQ(hints.front().render_node, base::identity::HostName("render-02"));
}

// Devices that wait little for their partial films fire no hint, over the same
// capped buffer. The two devices render 60 s between them, and wait a quarter
// of a second of those, less than the tenth from which the hint fires. The
// frame's line holds the film wait.
TEST(FrameReportTest,
     DevicesWaitingLittleOnTheirFilmsFireNoHintAndAreReported) {
  RenderNodeFrame brief = NodeOf(2, "render-02", 2, 16, PhaseTime(3.0));
  brief.figures->film_wait = PhaseTime(0.25);
  brief.measures.receive_buffer_ceiling = 208U * kKiB;
  const FrameReport report =
      ReportOf(64, {NodeOf(1, "render-01", 2, 16, PhaseTime(2.0)), brief});
  EXPECT_TRUE(ReportHints(report).empty());
  const auto line = base::bridge::json::Serialize(FrameLineOf(report));
  ASSERT_TRUE(line.has_value());
  EXPECT_NE(line->find(R"("film_wait_seconds":0.25,)"), std::string::npos)
      << *line;
}

// A render node whose machine reaches its container's memory limit fires
// memory-limit, about that render node.
TEST(FrameReportTest, ARenderNodesMemoryLimitFiresAboutIt) {
  RenderNodeFrame tight = NodeOf(1, "render-01", 1, 64, PhaseTime(2.0));
  tight.figures->system.memory_limit = 2U * kGiB;
  tight.figures->system.memory_limit_reached =
      base::machine::MemoryLimitHitCount(3);
  tight.figures->system.major_faults = base::machine::MajorFaultCount(5000);
  const std::vector<shared::metric::Hint> hints =
      ReportHints(ReportOf(64, {tight}));
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.front().rule, "memory-limit");
  EXPECT_EQ(hints.front().render_node, base::identity::HostName("render-01"));
}

// The summary line names the slowest sync and every render node lost. Of three
// render nodes, render node 2 syncs slowest, in 3.5 s. Render node 3 is lost,
// and sent no figures. So the line counts the 3 devices of the other two.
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

// A guided frame's summary says how long its learning phase took, and its
// line holds the phase's figures in a "guiding" object. An unguided frame's
// summary says nothing of guiding, and its object says why.
TEST(FrameReportTest, AGuidedFrameReportsItsLearningPhase) {
  FrameReport report =
      ReportOf(36, {NodeOf(1, "render-01", 2, 8, PhaseTime(2.0))});
  report.guiding.outcome = GuidingOutcome::kOffInScene;
  const std::string unguided = SummaryLine(report);
  EXPECT_EQ(unguided.find("learning"), std::string::npos) << unguided;
  const auto plain = base::bridge::json::Serialize(FrameLineOf(report));
  ASSERT_TRUE(plain.has_value());
  EXPECT_NE(plain->find(R"("guiding":{"guided":false,)"
                        R"("off_reason":"umbra:pathGuiding is off",)"
                        R"("seconds":null,)"),
            std::string::npos)
      << *plain;

  report.guiding = {
      .outcome = GuidingOutcome::kGuided,
      .learning = PhaseTime(2.5),
      .trace = PhaseTime(2.0),
      .train = PhaseTime(0.25),
      .send = PhaseTime(0.125),
      .render_node = base::identity::RenderNodeId{1},
      .cameras = base::quantity::ProductCount(1),
      .rounds = shared::pass::RoundCount(2),
      .passes = base::quantity::PassCount(8),
      .images = {shared::product::PixelWindow{
          .first = base::math::Point2i<base::math::Raster>(0, 0),
          .end = base::math::Point2i<base::math::Raster>(960, 402),
      }},
      .samples = shared::pass::LightSampleCount(4'100'000),
      .regions = base::bridge::openpgl::RegionCount(214),
      .field_bytes = base::quantity::Bytes(629'145),
      .sent_to = base::quantity::RenderNodeCount(3),
  };
  const std::string guided = SummaryLine(report);
  EXPECT_NE(guided.find("\n  learning: 2.50 s, guided\n"), std::string::npos)
      << guided;
  const auto line = base::bridge::json::Serialize(FrameLineOf(report));
  ASSERT_TRUE(line.has_value());
  EXPECT_NE(line->find(R"("guiding":{"guided":true,"off_reason":null,)"
                       R"("seconds":2.5,"trace_seconds":2.0,)"
                       R"("train_seconds":0.25,"send_seconds":0.125,)"
                       R"("render_node":1,"cameras":1,"rounds":2,"passes":8,)"
                       R"("images":[[960,402]],)"
                       R"("samples":4100000,"regions":214,)"
                       R"("field_bytes":629145,"sent_to":3})"),
            std::string::npos)
      << *line;
}

// The frame's line holds the frame's figures, then one entry per render
// node. Each entry holds each device's passes, batches, and time waiting
// for work.
TEST(FrameReportTest, TheLineHoldsEachDevicesPassesAndWaiting) {
  const FrameReport report =
      ReportOf(64, {NodeOf(1, "render-01", 2, 16, PhaseTime(2.0))});
  const auto line = base::bridge::json::Serialize(FrameLineOf(report));
  ASSERT_TRUE(line.has_value());
  EXPECT_EQ(line->rfind(R"({"frame":1001,)", 0), 0U) << *line;
  EXPECT_NE(line->find(R"("render_nodes":[{"number":1,"host":"render-01",)"),
            std::string::npos)
      << *line;
  EXPECT_NE(line->find(R"({"name":"cpu1","kind":"cpu","fit":"fits",)"),
            std::string::npos)
      << *line;
  // The render node's resident memory: its peak, what it held once it
  // committed, and the part of that which no other figure explains.
  EXPECT_NE(line->find(R"("peak_rss_bytes":2147483648,"rss_bytes":1073741824,)"
                       R"("uncounted_bytes":268435456,"sync":{)"),
            std::string::npos)
      << *line;
  EXPECT_NE(line->find(R"("passes":16,"dropped_samples":0,)"
                       R"("rays":{"camera":0,"bounce":0,"shadow":0},)"
                       R"("products":[{"passes":16,"batches":4,)"
                       R"("batch_seconds":7.25,"seconds":30)"),
            std::string::npos)
      << *line;
  EXPECT_NE(line->find(R"("waiting_seconds":1.5,)"), std::string::npos)
      << *line;
  EXPECT_NE(line->find(R"("film_interval_seconds":12.0,"film_seconds":0.25,)"),
            std::string::npos)
      << *line;
  EXPECT_EQ(line->find("hints"), std::string::npos) << *line;
}

// A product's entry holds its pixels, the pixels of its color that hold light,
// and the mean luminance of its color. A product with no color has neither,
// and both are null.
TEST(FrameReportTest, AProductHoldsTheFiguresOfItsColor) {
  FrameReport report =
      ReportOf(64, {NodeOf(1, "render-01", 1, 64, PhaseTime(2.0))});
  ProductReport aux = report.products.front();
  aux.file = "aux.exr";
  aux.lit_pixels = std::nullopt;
  aux.mean_luminance = std::nullopt;
  report.products.push_back(aux);
  const auto line = base::bridge::json::Serialize(FrameLineOf(report));
  ASSERT_TRUE(line.has_value());
  EXPECT_NE(line->find(R"({"file":"beauty.exr","pixels":4,"lit_pixels":3,)"
                       R"("mean_luminance":0.25,)"),
            std::string::npos)
      << *line;
  EXPECT_NE(line->find(R"({"file":"aux.exr","pixels":4,"lit_pixels":null,)"
                       R"("mean_luminance":null,)"),
            std::string::npos)
      << *line;
}

// A render node's entry holds the type and the kind of the scene's file
// system, for a mount. Both are null on a local disk.
TEST(FrameReportTest, TheLineHoldsTheScenesFileSystemOnAMount) {
  FrameReport report =
      ReportOf(64, {NodeOf(1, "render-01", 1, 16, PhaseTime(2.0)),
                    NodeOf(2, "render-02", 1, 16, PhaseTime(2.0)),
                    NodeOf(3, "render-03", 1, 16, PhaseTime(2.0))});
  report.render_nodes.at(0).figures->scene_file_system = {
      .kind = base::machine::FileSystemKind::kLocalDisk, .type = "xfs"};
  report.render_nodes.at(1).figures->scene_file_system = {
      .kind = base::machine::FileSystemKind::kNetworkMount, .type = "nfs"};
  report.render_nodes.at(2).figures->scene_file_system = {
      .kind = base::machine::FileSystemKind::kOtherMount, .type = "virtiofs"};
  const auto line = base::bridge::json::Serialize(FrameLineOf(report));
  ASSERT_TRUE(line.has_value());
  EXPECT_NE(line->find(R"("scene_file_system":null,)"
                       R"("scene_file_system_kind":null)"),
            std::string::npos)
      << *line;
  EXPECT_NE(line->find(R"("scene_file_system":"nfs",)"
                       R"("scene_file_system_kind":"network")"),
            std::string::npos)
      << *line;
  EXPECT_NE(line->find(R"("scene_file_system":"virtiofs",)"
                       R"("scene_file_system_kind":"other")"),
            std::string::npos)
      << *line;
}

// Samples dropped are counted for each device, and the frame warns of them
// once. A device drops a sample whose value is not a finite number. The warning
// gives the total, 2 + 5 + 30 = 37, and names the device that dropped the most.
// A frame that dropped none gives no warning.
TEST(FrameReportTest, ADroppedSampleIsCountedPerDeviceAndWarned) {
  FrameReport report =
      ReportOf(64, {NodeOf(1, "render-01", 2, 16, PhaseTime(2.0)),
                    NodeOf(2, "render-02", 2, 16, PhaseTime(3.0))});
  EXPECT_FALSE(DroppedSamplesWarning(report).has_value());
  network::protocol::RenderNodeFigures& second =
      *report.render_nodes.at(1).figures;
  second.devices.at(0).products.front().dropped_samples =
      base::quantity::SampleTotal(5);
  second.devices.at(1).products.front().dropped_samples =
      base::quantity::SampleTotal(30);
  report.render_nodes.at(0)
      .figures->devices.at(1)
      .products.front()
      .dropped_samples = base::quantity::SampleTotal(2);
  EXPECT_EQ(DroppedSamplesWarning(report),
            "Frame 1001: 37 samples dropped as NaN or infinite (most on "
            "render node 2 (render-02) cpu1)");
  const auto line = base::bridge::json::Serialize(FrameLineOf(report));
  ASSERT_TRUE(line.has_value());
  EXPECT_NE(line->find(R"({"name":"cpu1","kind":"cpu","fit":"fits",)"),
            std::string::npos)
      << *line;
  EXPECT_NE(
      line->find(
          R"("passes":16,"dropped_samples":30,"rays":{"camera":0,"bounce":0,"shadow":0},"products")"),
      std::string::npos)
      << *line;
  EXPECT_NE(
      line->find(
          R"("passes":16,"dropped_samples":0,"rays":{"camera":0,"bounce":0,"shadow":0},"products")"),
      std::string::npos)
      << *line;
}

// Each device's render of a product holds the rays it traced, by kind, and
// the device's entry sums them over its products. A device that sat the
// frame out rendered no product, so its rays are null.
TEST(FrameReportTest, ADeviceHoldsItsRaysPerProductAndSummed) {
  FrameReport report =
      ReportOf(64, {NodeOf(1, "render-01", 2, 16, PhaseTime(2.0))});
  network::protocol::RenderNodeFigures& node =
      *report.render_nodes.at(0).figures;
  network::protocol::DeviceFigures& cpu0 = node.devices.at(0);
  cpu0.products.front().rays = {.camera = shared::pass::RayCount(100),
                                .bounce = shared::pass::RayCount(250),
                                .shadow = shared::pass::RayCount(400)};
  cpu0.products.push_back(cpu0.products.front());
  cpu0.products.back().rays = {.camera = shared::pass::RayCount(1),
                               .bounce = shared::pass::RayCount(2),
                               .shadow = shared::pass::RayCount(3)};
  network::protocol::DeviceFigures& cpu1 = node.devices.at(1);
  cpu1.fit = shared::metric::CommitFit::kSatOut;
  cpu1.products.clear();
  const auto line = base::bridge::json::Serialize(FrameLineOf(report));
  ASSERT_TRUE(line.has_value());
  EXPECT_NE(line->find(R"("rays":{"camera":100,"bounce":250,"shadow":400}})"),
            std::string::npos)
      << *line;
  EXPECT_NE(line->find(R"("rays":{"camera":1,"bounce":2,"shadow":3}})"),
            std::string::npos)
      << *line;
  EXPECT_NE(line->find(R"("dropped_samples":0,)"
                       R"("rays":{"camera":101,"bounce":252,"shadow":403},)"),
            std::string::npos)
      << *line;
  EXPECT_NE(line->find(R"("dropped_samples":0,"rays":null,"products":[])"),
            std::string::npos)
      << *line;
}

// A render node whose T is held at the longest fires film-interval. In a
// run of several frames, the remedy is a render farm. A T held at no bound
// fires no hint, as the healthy frame shows.
TEST(FrameReportTest, AFilmIntervalHeldAtTheLongestFires) {
  FrameReport report =
      ReportOf(64, {NodeOf(1, "render-01", 2, 16, PhaseTime(2.0))});
  report.run_frames = base::quantity::FrameCount(24);
  report.render_nodes.front().measures.film_cost =
      std::chrono::duration<double>(2.0);
  report.render_nodes.front().measures.film_interval_held =
      FilmIntervalOf(PhaseTime(2.0), base::quantity::RenderNodeCount(4));
  const std::vector<shared::metric::Hint> hints = ReportHints(report);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.front().rule, "film-interval");
  EXPECT_EQ(hints.front().render_node, base::identity::HostName("render-01"));
  EXPECT_TRUE(hints.front().remedy.contains("render farm"))
      << hints.front().remedy;
}

// A device slowed down for a tenth of its render or more fires
// device-throttled. The hint names the render node and the device. Here heat
// slows cpu1 down for 6 s of its 30 s. Its entry in the frame's line holds the
// time and the reason. The heartbeats said nothing of cpu0, so its entry holds
// null for both.
TEST(FrameReportTest, ADeviceSlowedDownFiresAboutItAndIsReported) {
  RenderNodeFrame hot = NodeOf(1, "render-01", 2, 16, PhaseTime(2.0));
  hot.measures.slowdowns = {
      {.device = "cpu1", .thermal = PhaseTime(6.0), .power = PhaseTime(0.0)}};
  FrameReport report = ReportOf(64, {hot});
  report.hints = ReportHints(report);
  const std::vector<shared::metric::Hint>& hints = report.hints;
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.front().rule, "device-throttled");
  EXPECT_EQ(hints.front().render_node, base::identity::HostName("render-01"));
  EXPECT_EQ(hints.front().device, "cpu1");
  const auto line = base::bridge::json::Serialize(FrameLineOf(report));
  ASSERT_TRUE(line.has_value());
  EXPECT_NE(line->find(R"("waiting_seconds":1.5,"throttled_seconds":null,)"
                       R"("throttle_reason":null})"),
            std::string::npos)
      << *line;
  EXPECT_NE(line->find(R"("waiting_seconds":1.5,"throttled_seconds":6.0,)"
                       R"("throttle_reason":"thermal"})"),
            std::string::npos)
      << *line;
  EXPECT_NE(line->find(R"("device":"cpu1")"), std::string::npos) << *line;
}

// A render node whose GPUs compiled their programs fires gpu-compile about it,
// and its entry holds the compile's time. Without a compile, the same frame
// fires no hint, and the entry has no such member.
TEST(FrameReportTest, ARenderNodeThatCompiledFiresAndIsReported) {
  FrameReport report =
      ReportOf(64, {NodeOf(1, "render-01", 2, 16, PhaseTime(2.0))});
  EXPECT_TRUE(ReportHints(report).empty());
  const auto plain = base::bridge::json::Serialize(FrameLineOf(report));
  ASSERT_TRUE(plain.has_value());
  EXPECT_EQ(plain->find("compile_seconds"), std::string::npos) << *plain;

  report.render_nodes.front().figures->compile = PhaseTime(8.125);
  report.hints = ReportHints(report);
  ASSERT_EQ(report.hints.size(), 1U);
  EXPECT_EQ(report.hints.front().rule, "gpu-compile");
  EXPECT_EQ(report.hints.front().render_node,
            base::identity::HostName("render-01"));
  const auto line = base::bridge::json::Serialize(FrameLineOf(report));
  ASSERT_TRUE(line.has_value());
  EXPECT_NE(line->find(R"("compile_seconds":8.125)"), std::string::npos)
      << *line;
}

// A run on CPUs that left a GPU of the coordinator node's machine idle fires
// idle-gpu, however fast the frame. The hint is about the choice of devices, so
// it names no render node. Without an idle GPU, the same frame fires none.
TEST(FrameReportTest, ARunThatLeftAGpuIdleFires) {
  FrameReport report =
      ReportOf(64, {NodeOf(1, "render-01", 2, 16, PhaseTime(2.0))});
  EXPECT_TRUE(ReportHints(report).empty());
  report.idle_gpus = {"gpu0"};
  const std::vector<shared::metric::Hint> hints = ReportHints(report);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.front().rule, "idle-gpu");
  EXPECT_TRUE(hints.front().render_node.IsEmpty());
}

// A checkpoint whose write waits on the disk for half of its time or more fires
// checkpoint-io. The write takes 4 s, and is blocked for 3 s of them. The hint
// is about the coordinator node, so it names no render node. The frame's line
// holds each checkpoint written, and the CPU figures of the coordinator node's
// own machine. The periods of its CPU quota are null when the kernel gives
// none.
TEST(FrameReportTest, ACheckpointBlockedOnIoFiresAndIsReported) {
  FrameReport report =
      ReportOf(64, {NodeOf(1, "render-01", 2, 16, PhaseTime(2.0))});
  shared::metric::CheckpointWriteStatistics checkpoint;
  checkpoint.time = PhaseTime(4.0);
  checkpoint.bytes = 64U * kKiB;
  checkpoint.io.blocked = PhaseTime(3.0);
  checkpoint.io.written_bytes = 64U * kKiB;
  checkpoint.io.sampled_disk_blocked = PhaseTime(0.0);
  checkpoint.io.sampled_network_blocked = PhaseTime(0.0);
  report.checkpoints = {checkpoint};
  report.system.cpu_pressure = PhaseTime(0.5);
  const std::vector<shared::metric::Hint> hints = ReportHints(report);
  ASSERT_EQ(hints.size(), 1U);
  EXPECT_EQ(hints.front().rule, "checkpoint-io");
  EXPECT_TRUE(hints.front().render_node.IsEmpty());
  const auto line = base::bridge::json::Serialize(FrameLineOf(report));
  ASSERT_TRUE(line.has_value());
  EXPECT_NE(line->find(R"("checkpoints":[{"seconds":4.0,"bytes":65536,)"
                       R"("blocked_seconds":3.0,"major_faults":0,)"
                       R"("read_bytes":0,"written_bytes":65536,)"
                       R"("network_read_bytes":null,)"
                       R"("network_written_bytes":null,)"
                       R"("sampled_disk_blocked_seconds":0.0,)"
                       R"("sampled_network_blocked_seconds":0.0}])"),
            std::string::npos)
      << *line;
  EXPECT_NE(line->find(R"("peak_rss_bytes":1073741824,"system":{)"),
            std::string::npos)
      << *line;
  EXPECT_NE(line->find(R"("throttled_seconds":0.0,"quota_periods":null,)"
                       R"("throttled_periods":null,"cpus":8,)"
                       R"("cpu_pressure_seconds":0.5,)"
                       R"("cpu_usage_seconds":null})"),
            std::string::npos)
      << *line;
}

// The line holds the periods of the CPU quota, and those in which the quota
// stopped umbra, beside the kernel's throttled time. That time is added up
// over the CPUs. Here 40 periods of 100 ms are 4 s, and the quota stopped umbra
// in 12 of them. With several CPUs stopped at once, the time added up is 9 s.
TEST(FrameReportTest, TheLineHoldsThePeriodsOfTheCpuQuota) {
  FrameReport report =
      ReportOf(64, {NodeOf(1, "render-01", 2, 16, PhaseTime(2.0))});
  report.system.throttled = PhaseTime(9.0);
  report.system.quota_periods = {
      .passed = base::machine::QuotaPeriodCount(40),
      .throttled = base::machine::QuotaPeriodCount(12)};
  const auto line = base::bridge::json::Serialize(FrameLineOf(report));
  ASSERT_TRUE(line.has_value());
  EXPECT_NE(line->find(R"("throttled_seconds":9.0,"quota_periods":40,)"
                       R"("throttled_periods":12,"cpus":8,)"),
            std::string::npos)
      << *line;
}

}  // namespace
}  // namespace umbra::coordinator::run
