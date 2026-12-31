// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the text and the JSON that `umbra stats` makes of a run's reports
// (apps/umbra/stats_view.h). The tests check that:
// - a frame shows its time by phase, its products, its render nodes and
//   their devices, one figure or one subject per line;
// - a lost render node shows only what the coordinator node measured of it;
// - --node keeps one render node, and names those there are when it is
//   missing;
// - a run of several frames shows its totals, how its frames' times
//   spread, with a sparkline each, and the frames whose time stands out;
// - the IO lines show the bytes of network mounts, when not zero, and a
//   rate over the time blocked, when that time is not zero;
// - the films line shows the bytes received per second of the render, and the
//   render's time per film, but not for a lost render node or a render of no
//   time. A render node that sent no film has no time per film;
// - a run's totals sum the IO of its frames, network bytes included;
// - the hints of a rule show once, the slowest frame's, with how many
//   frames fired it;
// - the joined JSON holds the reports, each with its findings, and their
//   totals.
//
// The tests write the reports themselves, with the fields that the coordinator
// node writes. The figures are those of a render of examples/cornell_box.usda.

#include "stats_view.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "stats_fields.h"
#include "stats_files.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"

namespace umbra::umbra {
namespace {

using ::umbra::base::bridge::json::Value;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::quantity::FrameCount;
using ::umbra::stats::FrameFile;
using ::umbra::stats::FrameText;
using ::umbra::stats::JoinedReport;
using ::umbra::stats::MarkStyle;
using ::umbra::stats::RunNotCompleted;
using ::umbra::stats::RunText;

// The report of one frame of examples/cornell_box.usda, at `frame` (a JSON
// number, or null), that took `seconds`. Its render node 1 rendered it on
// one CPU device. Its product holds a denoise, as the report of an earlier
// build does, which the text leaves out. `nodes` holds more render nodes, and
// `members` more members of the report, each with a leading comma.
std::string Report(std::string_view frame, double seconds,
                   std::string_view nodes = {}, std::string_view members = {}) {
  return std::format(
      R"({{"schema":1,"run":{{"umbra":"0.5.0","commit":null,)"
      R"("scene":"examples/cornell_box.usda","settings":"/Render/final"}},)"
      R"("frame":{},"seconds":{},"end_seconds":9.3,"render_seconds":8.5,)"
      R"("peak_rss_bytes":568365056,)"
      R"("products":[{{"file":"output/cornell_box.exr","pixels":262144,)"
      R"("render":{{"samples_per_pixel":256,"films":9}},)"
      R"("denoise":{{"seconds":0.75,"device":"cpu"}},)"
      R"("write":{{"seconds":0.088,"bytes":1875930,"vars":5,"channels":15,)"
      R"("compression":"zip","blocked_seconds":null,"major_faults":0,)"
      R"("read_bytes":0,"written_bytes":1875968}}}}],)"
      R"("render_nodes":[{{"number":1,"host":"render-01","passes":256,)"
      R"("films":9,"received_bytes":113256833,"rate":30.2,)"
      R"("passes_returned":0,"film_interval_seconds":1.0,)"
      R"("film_seconds":0.021,)"
      R"("load":{{"seconds":0.0035,"layers":1,"prims":35,"layer_bytes":9005,)"
      R"("fileless_layers":0,"blocked_seconds":0.0,"major_faults":0,)"
      R"("read_bytes":0,"written_bytes":0}},)"
      R"("seconds":9.33,"peak_rss_bytes":181293056,)"
      R"("sync":{{"seconds":0.012,"prims":17,"triangles":30,)"
      R"("host_copy_bytes":6657,"prim_types":{{)"
      R"("meshes":{{"prims":7,"work_seconds":0.0038}},)"
      R"("materials":{{"prims":7,"work_seconds":0.0012}},)"
      R"("instancers":{{"prims":0,"work_seconds":0.0}}}},)"
      R"("dicing":{{"meshes":0,"work_seconds":0.0,"seconds":0.0,)"
      R"("cpu_seconds":0.0,"cage_triangles":0,"triangles":0}}}},)"
      R"("commit_seconds":0.0017,)"
      R"("devices":[{{"name":"cpu0","kind":"cpu","fit":"fits",)"
      R"("commit":{{"name":"cpu0","seconds":0.0016,"held_bytes":36712,)"
      R"("copied_bytes":16640,"copy_seconds":0.0,"structures_kept":0,)"
      R"("structures_refit":0,"structures_rebuilt":8,)"
      R"("structures_seconds":0.0015,"tlas_instances":8,)"
      R"("tlas_seconds":0.0001}},"passes":256,"dropped_samples":0,)"
      R"("rays":{{"camera":67108864,"bounce":134217728,"shadow":67108864}},)"
      R"("products":[{{"passes":256,"batches":126,"batch_seconds":0.067,)"
      R"("seconds":8.47,"waiting_seconds":0.0084,)"
      R"("rays":{{"camera":67108864,"bounce":134217728,)"
      R"("shadow":67108864}}}}],)"
      R"("waiting_seconds":0.933}}],)"
      R"("film_wait_seconds":0.0045,)"
      R"("system":{{"major_faults":1,"memory_stalled_seconds":0.0,)"
      R"("memory_limit_bytes":null,"memory_limit_reached":0,)"
      R"("cpu_limit":null,"throttled_seconds":0.0,"cpus":12}},)"
      R"("scene_file_system":null,"scene_file_system_kind":null}}{}]{}}})",
      frame, seconds, nodes, members);
}

// Render node 2, lost during the frame, as the coordinator node reports it.
constexpr std::string_view kLostNode =
    R"(,{"number":2,"host":"render-02","passes":128,"films":4,)"
    R"("received_bytes":1048576,"rate":4.3,"passes_returned":6,)"
    R"("film_interval_seconds":null,"film_seconds":null,)"
    R"("lost":true,"reason":"its connection closed"})";

// A hint, as the coordinator node reports it.
constexpr std::string_view kHint =
    R"(,"hints":[{"rule":"cpu-limit","figures":{},)"
    R"("finding":"the CPU limit held umbra back",)"
    R"("remedy":"podman run --cpus=12 ..."}])";

// `text` parsed. The test fails when it is not JSON.
Value Parsed(std::string_view text) {
  auto value = base::bridge::json::Parse(text);
  EXPECT_TRUE(value.has_value()) << value.error().message();
  return value.has_value() ? std::move(*value) : Value();
}

// The frames of `reports`, as JoinRuns would give them.
std::vector<FrameFile> Frames(const std::vector<std::string>& reports) {
  std::vector<FrameFile> frames;
  for (const std::string& report : reports) {
    frames.push_back({.path = {}, .report = Parsed(report)});
  }
  return frames;
}

// Whether `text` holds `line` as a whole line.
bool HasLine(std::string_view text, std::string_view line) {
  return text.find(std::format("\n{}\n", line)) != std::string_view::npos ||
         text.starts_with(std::format("{}\n", line));
}

// One frame shows every section, and each figure in its place. What is zero or
// absent shows no line: the frame synced no instancer, and diced no mesh. The
// denoise of the product shows no line either, since a run never denoises.
TEST(StatsViewTest, AFrameShowsItsPhasesProductsRenderNodesAndDevices) {
  const auto text =
      FrameText(Parsed(Report("null", 9.34)), std::nullopt, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  for (const std::string_view line : {
           "Run: examples/cornell_box.usda, /Render/final, umbra 0.5.0",
           "Frame default: 9.34 s",
           "  render: 8.50 s (91%)",
           "  write: 88 ms (1%)",
           "  peak RSS: 542 MiB, coordinator node",
           "Product output/cornell_box.exr",
           "  pixels: 262,144",
           "  samples per pixel: 256",
           "  films: 9",
           "  write: 88 ms, 1.79 MiB, 5 vars, 15 channels, zip",
           "  write IO: 0 major faults, 0 B read, 1.79 MiB written",
           "Render node 1 (render-01)",
           "  passes: 256, 30.2 passes/s",
           "  films: 9 films, 108 MiB received, 13.3 MB/s, every 944 ms, "
           "target 1.00 s, cost 21 ms",
           "  film wait: 5 ms",
           "  time: 9.33 s",
           "  load: 4 ms, 1 layer, 35 prims, 8.79 KiB",
           "  load IO: blocked 0 ms, 0 major faults, 0 B read, 0 B written",
           "  sync: 12 ms, 17 prims, 30 triangles, 6.5 KiB copied",
           "    prims: meshes 7 in 4 ms, materials 7 in 1 ms",
           "  commit: 2 ms",
           "  peak RSS: 173 MiB",
           "  system: 12 CPUs, 1 major fault, memory stalled 0 ms, "
           "throttled 0 ms",
           "  Device cpu0 (cpu): fits",
           "    commit: 2 ms, 35.9 KiB held, 16.3 KiB copied, copy 0 ms",
           "    structures: 8 rebuilt, 0 refit, 0 kept, 2 ms",
           "    TLAS: 8 instances, 0 ms",
           "    passes: 256 passes in 126 batches, each 67 ms",
           "    rays: 268.4M, 4.0 per sample, 31.7 Mrays/s (camera 25%, "
           "bounce 50%, shadow 25%)",
           "    waiting: 933 ms (10%)",
       }) {
    EXPECT_TRUE(HasLine(*text, line)) << "no line '" << line << "' in\n"
                                      << *text;
  }
  EXPECT_EQ(text->find("instancers"), std::string::npos) << *text;
  EXPECT_EQ(text->find("dicing"), std::string::npos) << *text;
  EXPECT_EQ(text->find("denoise"), std::string::npos) << *text;
  EXPECT_EQ(text->find(';'), std::string::npos) << *text;
}

// `report` with `from` replaced by `to`, once.
std::string Replaced(std::string report, std::string_view from,
                     std::string_view to) {
  const std::size_t at = report.find(from);
  EXPECT_NE(at, std::string::npos) << "no '" << from << "' in " << report;
  return at == std::string::npos ? report : report.replace(at, from.size(), to);
}

// A report without a `rays` member, or of a device that sat the frame
// out, holds no rays. Its device shows no rays line.
TEST(StatsViewTest, ADeviceWithoutRaysShowsNoRaysLine) {
  const std::string report = Replaced(
      Replaced(
          Report("null", 9.34),
          R"("rays":{"camera":67108864,"bounce":134217728,"shadow":67108864},)",
          ""),
      R"(,"rays":{"camera":67108864,"bounce":134217728,"shadow":67108864}})",
      "}");
  const auto text = FrameText(Parsed(report), std::nullopt, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_FALSE(text->contains("rays")) << *text;
  EXPECT_TRUE(HasLine(*text, "    waiting: 933 ms (10%)")) << *text;
}

// The "guiding" object of a frame whose learning phase took 0.5 s on render
// node 1.
constexpr std::string_view kGuided =
    R"(,"guiding":{"guided":true,"off_reason":null,"seconds":0.5,)"
    R"("trace_seconds":0.375,"train_seconds":0.0625,"send_seconds":0.007,)"
    R"("render_node":1,"cameras":1,"rounds":2,"passes":8,)"
    R"("images":[[960,402]],)"
    R"("samples":4100000,"regions":214,"field_bytes":629145,"sent_to":3})";

// The "guiding" object of a frame whose stage does not turn path guiding on.
constexpr std::string_view kUnguided =
    R"(,"guiding":{"guided":false,)"
    R"("off_reason":"umbra:pathGuiding is off",)"
    R"("seconds":null,"trace_seconds":null,"train_seconds":null,)"
    R"("send_seconds":null,"render_node":null,"cameras":null,"rounds":null,)"
    R"("passes":null,"samples":null,"regions":null,"field_bytes":null,)"
    R"("sent_to":null})";

// A guided frame shows its learning phase before its render, and a block of
// guiding: who traced, the training, and the field.
TEST(StatsViewTest, AGuidedFrameShowsItsLearningPhase) {
  const auto text = FrameText(Parsed(Report("1", 10.0, {}, kGuided)),
                              std::nullopt, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_TRUE(
      text->contains("Frame 1: 10.00 s\n"
                     "  learning: 500 ms (5%)\n"
                     "  render: 8.50 s (85%)\n"))
      << *text;
  EXPECT_TRUE(text->contains(
      "Guiding: on\n"
      "  trace: 375 ms, 8 passes of 960 × 402, 1 camera, render node 1 "
      "(render-01)\n"
      "  train: 63 ms, 2 rounds, 4,100,000 samples\n"
      "  field: 214 regions, 614 KiB, sent to 3 render nodes in 7 ms\n"))
      << *text;
}

// An unguided frame shows why in one line, and no learning phase. A run's
// totals count the frames guided.
TEST(StatsViewTest, AnUnguidedFrameSaysWhy) {
  const auto text = FrameText(Parsed(Report("1", 10.0, {}, kUnguided)),
                              std::nullopt, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_FALSE(text->contains("learning")) << *text;
  EXPECT_TRUE(HasLine(*text, "Guiding: off, umbra:pathGuiding is off"))
      << *text;

  const std::string run = RunText(Frames({
                                      Report("1", 10.0, {}, kGuided),
                                      Report("2", 10.0, {}, kUnguided),
                                  }),
                                  {}, MarkStyle::kNone);
  EXPECT_TRUE(HasLine(run, "  learning: 500 ms (3%), 250 ms per frame")) << run;
  EXPECT_TRUE(HasLine(run, "  guided: 1 of 2 frames")) << run;
}

// The load's IO of Report(), and the write's.
constexpr std::string_view kLoadIo = R"("read_bytes":0,"written_bytes":0})";
constexpr std::string_view kWriteIo =
    R"("read_bytes":0,"written_bytes":1875968})";

// Bytes over network mounts follow those of the disks. The load read and wrote
// some. The write read none, so only what it wrote shows.
TEST(StatsViewTest, TheIoLinesShowTheBytesOfNetworkMounts) {
  std::string report = Replaced(
      Report("null", 9.34), kLoadIo,
      R"("read_bytes":0,"written_bytes":0,"network_read_bytes":1288490188,)"
      R"("network_written_bytes":4194304})");
  report = Replaced(
      report, kWriteIo,
      R"("read_bytes":0,"written_bytes":1875968,"network_read_bytes":0,)"
      R"("network_written_bytes":1875968})");
  const auto text = FrameText(Parsed(report), std::nullopt, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  for (const std::string_view line : {
           "  load IO: blocked 0 ms, 0 major faults, 0 B read, 0 B written, "
           "1.2 GiB read from network mounts, "
           "4 MiB written to network mounts",
           "  write IO: 0 major faults, 0 B read, 1.79 MiB written, "
           "1.79 MiB written to network mounts",
       }) {
    EXPECT_TRUE(HasLine(*text, line)) << "no line '" << line << "' in\n"
                                      << *text;
  }
}

// The dicing line counts the cage's triangles, as it counts the triangles
// diced from them. A render node that dices 2 meshes of 1,536 cage
// triangles shows "1,536 cage triangles".
TEST(StatsViewTest, TheDicingLineCountsTheCageTriangles) {
  const std::string report =
      Replaced(Report("null", 9.34),
               R"("dicing":{"meshes":0,"work_seconds":0.0,"seconds":0.0,)"
               R"("cpu_seconds":0.0,"cage_triangles":0,"triangles":0})",
               R"("dicing":{"meshes":2,"work_seconds":0.0,"seconds":0.0,)"
               R"("cpu_seconds":0.0,"cage_triangles":1536,"triangles":24576})");
  const auto text = FrameText(Parsed(report), std::nullopt, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_NE(text->find("2 meshes"), std::string::npos) << *text;
  EXPECT_NE(text->find("1,536 cage triangles, 24,576 triangles"),
            std::string::npos)
      << *text;
}

// The scene's file system shows its kind beside its type.
TEST(StatsViewTest, TheScenesFileSystemShowsItsKind) {
  const std::string report =
      Replaced(Report("null", 9.34),
               R"("scene_file_system":null,"scene_file_system_kind":null)",
               R"("scene_file_system":"virtiofs",)"
               R"("scene_file_system_kind":"other")");
  const auto text = FrameText(Parsed(report), std::nullopt, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_TRUE(HasLine(*text, "  scene file system: virtiofs, other mount"))
      << *text;
}

// Network bytes that are zero, or null on a machine without a network mount,
// are left out. The load has zeros and the write has nulls.
TEST(StatsViewTest, TheIoLinesLeaveOutNullOrZeroNetworkBytes) {
  std::string report =
      Replaced(Report("null", 9.34), kLoadIo,
               R"("read_bytes":0,"written_bytes":0,"network_read_bytes":0,)"
               R"("network_written_bytes":0})");
  report = Replaced(
      report, kWriteIo,
      R"("read_bytes":0,"written_bytes":1875968,"network_read_bytes":null,)"
      R"("network_written_bytes":null})");
  const auto text = FrameText(Parsed(report), std::nullopt, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_TRUE(HasLine(*text,
                      "  load IO: blocked 0 ms, 0 major faults, 0 B read, "
                      "0 B written"))
      << *text;
  EXPECT_TRUE(HasLine(*text,
                      "  write IO: 0 major faults, 0 B read, "
                      "1.79 MiB written"))
      << *text;
  EXPECT_EQ(text->find("network"), std::string::npos) << *text;
}

// A write blocked for 500 ms that wrote 1.79 MiB moved 3.8 MB per second
// while blocked.
TEST(StatsViewTest, AnIoLineShowsItsThroughputWhileBlocked) {
  const std::string report = Replaced(
      Report("null", 9.34), R"("compression":"zip","blocked_seconds":null,)",
      R"("compression":"zip","blocked_seconds":0.5,)");
  const auto text = FrameText(Parsed(report), std::nullopt, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_TRUE(HasLine(*text,
                      "  write IO: blocked 500 ms, 0 major faults, 0 B read, "
                      "1.79 MiB written, 3.8 MB/s while blocked"))
      << *text;
}

// A render of no time gives its films no rate, and no time per film.
TEST(StatsViewTest, TheFilmsLineHasNoRateOverNoTime) {
  const std::string report =
      Replaced(Report("null", 9.34), R"("render_seconds":8.5,)",
               R"("render_seconds":0.0,)");
  const auto text = FrameText(Parsed(report), std::nullopt, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_TRUE(HasLine(*text,
                      "  films: 9 films, 108 MiB received, target 1.00 s, "
                      "cost 21 ms"))
      << *text;
}

// A render node that sent no film has no time per film.
TEST(StatsViewTest, TheFilmsLineHasNoTimePerFilmWithoutFilms) {
  const std::string report = Replaced(
      Replaced(Report("null", 9.34), R"("films":9,"received_bytes":113256833,)",
               R"("films":0,"received_bytes":1024,)"),
      R"("film_seconds":0.021,)", R"("film_seconds":null,)");
  const auto text = FrameText(Parsed(report), std::nullopt, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_TRUE(HasLine(*text,
                      "  films: 0 films, 1 KiB received, 120.5 B/s, "
                      "target 1.00 s"))
      << *text;
}

// A render node that was lost sent no figures of its own. It shows its passes,
// those that came back, and its films, without a rate or a time per film.
TEST(StatsViewTest, ALostRenderNodeShowsTheCoordinatorNodesMeasuresAlone) {
  const auto text = FrameText(Parsed(Report("1001", 9.34, kLostNode)),
                              std::nullopt, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_TRUE(HasLine(*text, "Frame 1001: 9.34 s")) << *text;
  EXPECT_TRUE(
      HasLine(*text, "Render node 2 (render-02), lost: its connection closed"))
      << *text;
  EXPECT_TRUE(HasLine(*text, "  returned: 6 passes")) << *text;
  EXPECT_TRUE(
      text->ends_with("Render node 2 (render-02), lost: its connection closed\n"
                      "  passes: 128, 4.3 passes/s\n"
                      "  returned: 6 passes\n"
                      "  films: 4 films, 1 MiB received\n"))
      << *text;
}

// With --node=2, the text has the run, the frame and render node 2, and nothing
// else.
TEST(StatsViewTest, NodeKeepsOneRenderNode) {
  const auto text = FrameText(Parsed(Report("1001", 9.34, kLostNode)),
                              std::uint64_t{2}, MarkStyle::kNone);
  ASSERT_TRUE(text.has_value()) << text.error().message();
  EXPECT_EQ(*text,
            "Run: examples/cornell_box.usda, /Render/final, umbra 0.5.0\n"
            "Frame 1001: 9.34 s\n"
            "Render node 2 (render-02), lost: its connection closed\n"
            "  passes: 128, 4.3 passes/s\n"
            "  returned: 6 passes\n"
            "  films: 4 films, 1 MiB received\n");
}

// A --node that the frame does not have is refused, and the error lists those
// it has.
TEST(StatsViewTest, NodeNamesTheRenderNodesThereAre) {
  const auto text = FrameText(Parsed(Report("1001", 9.34, kLostNode)),
                              std::uint64_t{3}, MarkStyle::kNone);
  ASSERT_FALSE(text.has_value());
  EXPECT_EQ(text.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_EQ(text.error().message(),
            "stats: frame 1001 has no render node 3; it has 1, 2");
}

// Two frames, of 10 s and 12 s, show the whole text of a run. The times add up
// to 22 s, and their median is 11 s. The render times are equal, so their
// sparkline is flat.
TEST(StatsViewTest, ARunShowsItsTotalsAndTheSpreadOfItsFrames) {
  const std::vector<FrameFile> frames = Frames({
      Report("1", 10.0, {}, kHint),
      Report("2", 12.0, {}, kHint),
  });
  EXPECT_EQ(RunText(frames, {}, MarkStyle::kNone),
            "Run: examples/cornell_box.usda, /Render/final, umbra 0.5.0\n"
            "Frames 1 to 2: 2 frames in 22.00 s\n"
            "  render: 17.00 s (77%), 8.50 s per frame\n"
            "  write: 176 ms (1%), 88 ms per frame\n"
            "  rays: 536.9M, 4.0 per sample, 31.6 Mrays/s\n"
            "  frame time: median 11.00 s, 95th percentile 12.00 s,"
            " 10.00 s to 12.00 s\n"
            "    ▁█\n"
            "  render time: median 8.50 s, 95th percentile 8.50 s,"
            " 8.50 s to 8.50 s\n"
            "    ▁▁\n"
            "  frames over 1.5× the median: none\n"
            "  frames to look at: none\n"
            "  slowest frame: 2, 12.00 s\n"
            "  peak RSS: 542 MiB, coordinator node, frame 1\n"
            "  load IO: blocked 0 ms, 0 B read, 0 B written\n"
            "  write IO: 0 B read, 3.58 MiB written\n"
            "  films: 216 MiB received, 13.3 MB/s\n"
            "hint: the CPU limit held umbra back\n"
            "      podman run --cpus=12 ...\n"
            "      in 2 of 2 frames, as in frame 2, the slowest\n");
}

// The runs that have not completed show in one line under the frames'
// heading, each with the frames it has written.
TEST(StatsViewTest, ARunNamesItsRunsNotCompleted) {
  const std::vector<FrameFile> frames = Frames({
      Report("1", 10.0, {}, kHint),
      Report("25", 12.0, {}, kHint),
  });
  const std::vector<RunNotCompleted> not_completed = {
      {.name = "25-48", .written = FrameCount(12), .frames = FrameCount(24)},
      {.name = "49-49", .written = FrameCount(0), .frames = FrameCount(1)},
  };
  const std::string text = RunText(frames, not_completed, MarkStyle::kNone);
  EXPECT_TRUE(
      text.contains("Frames 1 to 25: 2 frames in 22.00 s\n"
                    "  runs not completed: 25-48 (12 of 24 frames), "
                    "49-49 (0 of 1 frame)\n"
                    "  render: "))
      << text;
}

// A cpu-pressure hint whose finding gives `waited`, the frame's own figure.
std::string PressureHint(std::string_view waited) {
  return std::format(
      R"(,"hints":[{{"rule":"cpu-pressure","figures":{{}},)"
      R"("finding":"umbra's threads waited for a CPU {}","remedy":"top"}}])",
      waited);
}

// Three of four frames fired the same rule, each with its own figure. The text
// shows the hint of frame 2, the slowest of the three, and says that there were
// three.
TEST(StatsViewTest, ARunShowsTheHintsOfARuleOnceFromItsSlowestFrame) {
  const std::string text =
      RunText(Frames({
                  Report("1", 10.0, {}, PressureHint("100 ms")),
                  Report("2", 12.0, {}, PressureHint("700 ms")),
                  Report("3", 11.0),
                  Report("4", 9.0, {}, PressureHint("50 ms")),
              }),
              {}, MarkStyle::kNone);
  EXPECT_TRUE(HasLine(text, "hint: umbra's threads waited for a CPU 700 ms"))
      << text;
  EXPECT_FALSE(text.contains("100 ms")) << text;
  EXPECT_FALSE(text.contains("waited for a CPU 50 ms")) << text;
  EXPECT_TRUE(
      HasLine(text, "      in 3 of 4 frames, as in frame 2, the slowest"))
      << text;
}

// A frame stands out when it takes over 1.5 times the median. The median is 10
// s, so the frame of 16 s does, and the one of exactly 15 s does not.
TEST(StatsViewTest, ARunNamesTheFramesOverOneAndAHalfTimesTheMedian) {
  const std::string text = RunText(Frames({
                                       Report("1", 10.0),
                                       Report("2", 16.0),
                                       Report("3", 10.0),
                                       Report("4", 15.0),
                                       Report("5", 10.0),
                                   }),
                                   {}, MarkStyle::kNone);
  EXPECT_TRUE(HasLine(text, "  frames over 1.5× the median: 2")) << text;
}

// Ten of 21 frames stand out: they take 9 s, and the median is 1 s. The line
// names the first eight, and counts the other two.
TEST(StatsViewTest, ARunNamesEightOutliersAndCountsTheRest) {
  std::vector<std::string> reports;
  for (int frame = 1; frame <= 21; ++frame) {
    reports.push_back(Report(std::to_string(frame), frame <= 11 ? 1.0 : 9.0));
  }
  const std::string text = RunText(Frames(reports), {}, MarkStyle::kNone);
  EXPECT_TRUE(
      HasLine(text,
              "  frames over 1.5× the median: 12, 13, 14, 15, 16, 17, 18, 19"
              " and 2 more"))
      << text;
}

// Frame 2 loaded its stage from NFS: 1.2 GiB read and 4 MiB written,
// blocked for 500 ms. The totals hold its bytes, which frame 1 lacks.
std::vector<FrameFile> FramesWithANetworkLoad() {
  return Frames({
      Report("1", 10.0),
      Replaced(Report("2", 12.0),
               R"("blocked_seconds":0.0,"major_faults":0,)"
               R"("read_bytes":0,"written_bytes":0})",
               R"("blocked_seconds":0.5,"major_faults":0,)"
               R"("read_bytes":0,"written_bytes":0,)"
               R"("network_read_bytes":1288490188,)"
               R"("network_written_bytes":4194304})"),
  });
}

// The total has the network bytes of the one frame that holds any. The rate is
// over the 500 ms blocked: 1.2 GiB and 4 MiB in half a second are 2.6 GB/s.
TEST(StatsViewTest, ARunSumsTheBytesOfNetworkMounts) {
  const std::string text =
      RunText(FramesWithANetworkLoad(), {}, MarkStyle::kNone);
  EXPECT_TRUE(HasLine(text,
                      "  load IO: blocked 500 ms, 0 B read, 0 B written, "
                      "1.2 GiB read from network mounts, "
                      "4 MiB written to network mounts, "
                      "2.6 GB/s while blocked"))
      << text;
}

// The JSON has the same sums as the text. The write has no network figure, so
// none of its own shows.
TEST(StatsViewTest, TheJoinedTotalsHoldTheBytesOfNetworkMounts) {
  const Value joined = JoinedReport(FramesWithANetworkLoad());
  const Value* const totals = base::bridge::json::Find(joined, "totals");
  ASSERT_NE(totals, nullptr);
  const auto written = base::bridge::json::Serialize(*totals);
  ASSERT_TRUE(written.has_value());
  EXPECT_TRUE(written->contains(
      R"("load_blocked_seconds":0.5,"load_read_bytes":0,)"
      R"("load_written_bytes":0,"load_network_read_bytes":1288490188,)"
      R"("load_network_written_bytes":4194304,"write_read_bytes":0,)"))
      << *written;
}

// The JSON holds each report as it was read, and the sums of the two frames. No
// write was measured as blocked, so that member is left out.
TEST(StatsViewTest, TheJoinedReportHoldsTheReportsAndTheirTotals) {
  const std::vector<FrameFile> frames = Frames({
      Report("1", 10.0),
      Report("2", 12.0),
  });
  const Value joined = JoinedReport(frames);
  const Value* const totals = base::bridge::json::Find(joined, "totals");
  ASSERT_NE(totals, nullptr);
  const auto written = base::bridge::json::Serialize(*totals);
  ASSERT_TRUE(written.has_value());
  EXPECT_EQ(*written,
            R"({"frames":2,"seconds":22.0,"render_seconds":17.0,)"
            R"("write_seconds":0.176,)"
            R"("rays_camera":134217728,"rays_bounce":268435456,)"
            R"("rays_shadow":134217728,)"
            R"("peak_rss_bytes":568365056,"load_blocked_seconds":0.0,)"
            R"("load_read_bytes":0,"load_written_bytes":0,)"
            R"("write_read_bytes":0,"write_written_bytes":3751936,)"
            R"("received_bytes":226513666,"dropped_samples_median":0})");
  const Value* const reports = base::bridge::json::Find(joined, "frames");
  ASSERT_NE(reports, nullptr);
  const auto& joined_frames =
      std::get<base::bridge::json::Array>(reports->data());
  ASSERT_EQ(joined_frames.size(), 2U);
  // Each report gains its findings. These frames have none.
  for (const Value& report : joined_frames) {
    const Value* const findings = base::bridge::json::Find(report, "findings");
    ASSERT_NE(findings, nullptr);
    EXPECT_TRUE(std::get<base::bridge::json::Array>(findings->data()).empty());
  }
}

}  // namespace
}  // namespace umbra::umbra
