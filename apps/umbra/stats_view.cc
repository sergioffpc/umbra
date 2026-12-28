// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra stats` lays out the figures of a run's stats files. What it shows
// is in apps/umbra/stats_view.h, and what each field means is in
// apps/umbra/diagnostics.md.
//
// Each section of the text has a function that adds its lines. A line is made
// of parts, and a figure that is missing leaves its part out
// (apps/umbra/stats_fields.h). Lines::Mark draws the figures that
// apps/umbra/stats_marks.h says to mark.

#include "stats_view.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "stats_fields.h"
#include "stats_files.h"
#include "stats_guiding.h"
#include "stats_hints.h"
#include "stats_io.h"
#include "stats_marks.h"
#include "stats_spread.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/metric/commit_figures.h"

namespace umbra::stats {
namespace {

using ::umbra::base::bridge::json::Array;
using ::umbra::base::bridge::json::Find;
using ::umbra::base::bridge::json::Member;
using ::umbra::base::bridge::json::Object;
using ::umbra::base::bridge::json::Value;
using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The run that `report` measured: its scene, its settings and its build.
std::string RunLine(const Value& report) {
  return Child(report, "run") == nullptr
             ? std::string("Run: unknown")
             : std::format("Run: {}, {}", SceneOf(report), BuildOf(report));
}

// Adds the frame's heading, its time split by phase, and what else the
// coordinator node measured of itself: its peak memory and its checkpoints.
void AddFrameFigures(Lines& lines, const Value& report) {
  const Seconds whole = TimeOf(report, "seconds").value_or(Seconds());
  const Seconds render = TimeOf(report, "render_seconds").value_or(Seconds());
  const ProductTimes times = ProductTimesOf(report);
  lines.Add(0, std::format("Frame {}: {}", FrameName(report), Duration(whole)));
  lines.Add(1, "learning", LearningLine(report, whole));
  lines.Add(
      1, "render",
      std::format("{} ({})", Duration(render), Percentage(render, whole)));
  if (times.denoised > 0) {
    lines.Add(1, "denoise",
              std::format("{} ({})", Duration(times.denoise),
                          Percentage(times.denoise, whole)));
  }
  lines.Add(1, "write",
            std::format("{} ({})", Duration(times.write),
                        Percentage(times.write, whole)));
  lines.Add(
      1, "peak RSS",
      Joined({
          BytesPart(Size(report, "peak_rss_bytes")),
          Count(report, "peak_rss_bytes").has_value() ? "coordinator node" : "",
      }));
  lines.Add(1, "checkpoints", CheckpointsLine(lines, CheckpointsOf(report)));
}

// The IO of a load or a write: its time blocked on IO, its page faults
// that read the disk, the bytes it moved, and their rate while blocked.
// `hinted` says whether a hint is about that IO.
std::string PhaseIoLine(const Lines& lines, const Value& phase,
                        Attention hinted) {
  PhaseIo figures = PhaseIoOf(phase);
  figures.hinted = hinted;
  return IoLine(lines, figures, Count(phase, "major_faults"));
}

// Adds the write of a product: its time, its file, and its IO. `hinted` says
// whether a hint is about that IO.
void AddWrite(Lines& lines, const Value& write, Attention hinted) {
  lines.Add(1, "write",
            Joined({
                DurationPart(TimeOf(write, "seconds")),
                BytesPart(Size(write, "bytes")),
                CountPart(Count(write, "vars"), "var", "vars"),
                CountPart(Count(write, "channels"), "channel", "channels"),
                std::string(Text(write, "compression")),
            }));
  lines.Add(1, "write IO", PhaseIoLine(lines, write, hinted));
}

// Adds a product of the frame that `report` reports: its pixels, its render,
// its denoise and its write.
void AddProduct(Lines& lines, const Value& report, const Value& product) {
  lines.Add(0, std::format("Product {}", Text(product, "file")));
  lines.Add(1, "pixels", NumberPart(Count(product, "pixels")));
  if (const Value* const render = Child(product, "render")) {
    lines.Add(1, "samples per pixel",
              lines.Mark(NumberPart(Count(*render, "samples_per_pixel")),
                         HintOnSamples(report)));
    lines.Add(1, "films", NumberPart(Count(*render, "films")));
  }
  if (const Value* const denoise = Child(product, "denoise")) {
    lines.Add(1, "denoise",
              Joined({
                  DurationPart(TimeOf(*denoise, "seconds")),
                  std::string(Text(*denoise, "device")),
              }));
  }
  if (const Value* const write = Child(product, "write")) {
    AddWrite(lines, *write, HintOnWrite(report, product));
  }
}

// The heading of a render node: its number and host, and why it left or
// was lost.
std::string RenderNodeHeading(const Lines& lines, const Value& node) {
  std::string heading =
      std::format("Render node {} ({})", Count(node, "number").value_or(0),
                  Text(node, "host"));
  if (Find(node, "lost") != nullptr) {
    heading += ", " + lines.Mark(std::format("lost: {}", Text(node, "reason")),
                                 Attention::kMarked);
  }
  if (const std::string_view left = Text(node, "left"); !left.empty()) {
    heading += std::format(", left: {}", left);
  }
  return heading;
}

// How often a render node sent a partial film: the render's time, `render`,
// over the count of its films. With 4 films in 26 s, it is 26 / 4 = 6.5 s. None
// without a film, or over no time.
std::optional<Seconds> TimePerFilm(std::optional<std::uint64_t> films,
                                   std::optional<Seconds> render) {
  if (!films.has_value() || *films == 0 || !render.has_value() ||
      *render <= Seconds::zero()) {
    return std::nullopt;
  }
  return *render / static_cast<double>(*films);
}

// Adds what the coordinator node measured of a render node: its passes, and its
// partial films. `report` is that of its frame. The rate of the films, and how
// often one came, are over the render's time, `render`. The caller gives no
// time for a lost render node, which stopped sending before the render ended.
// Its films then have neither. The target is the film interval that the
// coordinator node chose (include/umbra/coordinator/run/film_interval.h).
void AddRenderNodeFilms(Lines& lines, const Value& report, const Value& node,
                        std::optional<Seconds> render) {
  const std::optional<double> rate = Number(node, "rate");
  lines.Add(1, "passes",
            Joined({
                NumberPart(Count(node, "passes")),
                rate.has_value() ? base::diagnostic::FormatRate(*rate, "passes")
                                 : std::string(),
            }));
  if (Count(node, "passes_returned").value_or(0) > 0) {
    lines.Add(
        1, "returned",
        lines.Mark(CountPart(Count(node, "passes_returned"), "pass", "passes"),
                   Attention::kMarked));
  }
  const std::optional<std::uint64_t> films = Count(node, "films");
  lines.Add(1, "films",
            Joined({
                CountPart(films, "film", "films"),
                BytesPart(Size(node, "received_bytes"), "received"),
                BytesRatePart(Size(node, "received_bytes"), render),
                DurationPart(TimePerFilm(films, render), "every"),
                DurationPart(TimeOf(node, "film_interval_seconds"), "target"),
                lines.Mark(DurationPart(TimeOf(node, "film_seconds"), "cost"),
                           HintOnNode(report, node, "film-interval")),
            }));
}

// Adds the load of the stage by a render node, with its IO. `hinted` says
// whether a hint is about that IO.
void AddLoad(Lines& lines, const Value& load, Attention hinted) {
  lines.Add(1, "load",
            Joined({
                DurationPart(TimeOf(load, "seconds")),
                CountPart(Count(load, "layers"), "layer", "layers"),
                CountPart(Count(load, "prims"), "prim", "prims"),
                BytesPart(Size(load, "layer_bytes")),
                Count(load, "fileless_layers").value_or(0) > 0
                    ? CountPart(Count(load, "fileless_layers"),
                                "fileless layer", "fileless layers")
                    : std::string(),
            }));
  lines.Add(1, "load IO", PhaseIoLine(lines, load, hinted));
}

// Adds the dicing of a render node's subdivided meshes, when it diced any.
void AddDicing(Lines& lines, const Value& dicing) {
  if (Count(dicing, "meshes").value_or(0) == 0) {
    return;
  }
  lines.Add(2, "dicing",
            Joined({
                CountPart(Count(dicing, "meshes"), "mesh", "meshes"),
                DurationPart(TimeOf(dicing, "seconds")),
                DurationPart(TimeOf(dicing, "cpu_seconds"), "CPU"),
                CountPart(Count(dicing, "cage_triangles"), "cage triangle",
                          "cage triangles"),
                CountPart(Count(dicing, "triangles"), "triangle", "triangles"),
            }));
}

// One type of prim that a render node synced, as "<type> <prims> in
// <time>", or empty when it synced no prim of the type.
std::string PrimTypeText(const Member& type) {
  const std::uint64_t prims = Count(type.value, "prims").value_or(0);
  if (prims == 0) {
    return {};
  }
  const std::optional<Seconds> work = TimeOf(type.value, "work_seconds");
  return work.has_value()
             ? std::format("{} {} in {}", type.name, prims, Duration(*work))
             : std::format("{} {}", type.name, prims);
}

// The prims that a render node synced, by type, joined by commas:
// "meshes 7 in 4 ms, materials 7 in 1 ms". A type with no prim synced is
// left out.
std::string PrimTypesText(const Value& types) {
  std::string text;
  for (const Member& type : std::get<Object>(types.data())) {
    const std::string part = PrimTypeText(type);
    if (!part.empty()) {
      text += text.empty() ? part : ", " + part;
    }
  }
  return text;
}

// Adds the sync of a render node, its prims by type, and its dicing.
void AddSync(Lines& lines, const Value& sync) {
  lines.Add(1, "sync",
            Joined({
                DurationPart(TimeOf(sync, "seconds")),
                CountPart(Count(sync, "prims"), "prim", "prims"),
                CountPart(Count(sync, "triangles"), "triangle", "triangles"),
                BytesPart(Size(sync, "host_copy_bytes"), "copied"),
            }));
  if (const Value* const types = Child(sync, "prim_types")) {
    lines.Add(2, "prims", PrimTypesText(*types));
  }
  if (const Value* const dicing = Child(sync, "dicing")) {
    AddDicing(lines, *dicing);
  }
}

// The machine of the render node `node` over the frame that `report` reports,
// from `system`: its CPUs and limits, and what held it back. The time that its
// memory stalled, and that it was throttled, are shares of its time on the
// frame.
std::string SystemLine(const Lines& lines, const Value& report,
                       const Value& node, const Value& system) {
  const std::optional<double> cpu_limit = Number(system, "cpu_limit");
  const std::optional<Seconds> time = TimeOf(node, "seconds");
  const std::optional<Seconds> stalled =
      TimeOf(system, "memory_stalled_seconds");
  const std::optional<Seconds> throttled = TimeOf(system, "throttled_seconds");
  return Joined({
      CountPart(Count(system, "cpus"), "CPU", "CPUs"),
      cpu_limit.has_value() ? std::format("CPU limit {:.1f}", *cpu_limit)
                            : std::string(),
      BytesPart(Size(system, "memory_limit_bytes"), "memory limit"),
      Count(system, "memory_limit_reached").value_or(0) > 0
          ? lines.Mark(
                CountPart(Count(system, "memory_limit_reached"),
                          "memory limit reached", "memory limits reached"),
                HintOnNode(report, node, "memory-limit"))
          : std::string(),
      CountPart(Count(system, "major_faults"), "major fault", "major faults"),
      lines.Mark(DurationPart(stalled, "memory stalled"),
                 Either(WaitingOf(stalled, time),
                        HintOnNode(report, node, "memory-stall"))),
      lines.Mark(DurationPart(throttled, "throttled"),
                 Either(WaitingOf(throttled, time),
                        HintOnNode(report, node, "cpu-limit"))),
  });
}

// The passes of a device, and the batches it took them in: "256 passes in 126
// batches, each 67 ms". The time is the mean over the batches of every product.
std::string BatchesLine(const Value& device) {
  std::uint64_t batches = 0;
  Seconds batching{};
  for (const Value& product : Elements(device, "products")) {
    const std::uint64_t taken = Count(product, "batches").value_or(0);
    batches += taken;
    batching += static_cast<double>(taken) *
                TimeOf(product, "batch_seconds").value_or(Seconds());
  }
  return Joined({
      std::format("{} in {}",
                  CountPart(Count(device, "passes"), "pass", "passes"),
                  Counted(batches, "batch", "batches")),
      batches > 0
          ? DurationPart(batching / static_cast<double>(batches), "each")
          : std::string(),
  });
}

// The bytes of each kind that `kinds` holds, as "<bytes> <kind>", joined by
// commas: "4 MiB points, 1.2 MiB structures". `kinds` holds each as
// "<kind>_bytes". A kind of no bytes is left out. Empty without `kinds`.
std::string KindsText(const Value* UMBRA_NULLABLE kinds) {
  if (kinds == nullptr) {
    return {};
  }
  std::string text;
  for (const std::string_view kind : contract::metric::kMemoryKindNames) {
    const std::optional<base::quantity::Bytes> bytes =
        Size(*kinds, std::format("{}_bytes", kind));
    if (bytes.has_value() && *bytes > base::quantity::Bytes()) {
      text += std::format("{}{} {}", text.empty() ? "" : ", ", *bytes, kind);
    }
  }
  return text;
}

// Adds a device's commit: its time and memory, its acceleration
// structures, and its TLAS.
void AddDeviceCommit(Lines& lines, const Value& commit) {
  lines.Add(2, "commit",
            Joined({
                DurationPart(TimeOf(commit, "seconds")),
                BytesPart(Size(commit, "held_bytes"), "held"),
                BytesPart(Size(commit, "copied_bytes"), "copied"),
                DurationPart(TimeOf(commit, "copy_seconds"), "copy"),
            }));
  lines.Add(2, "held", KindsText(Child(commit, "held_by_kind")));
  lines.Add(
      2, "structures",
      Joined({
          CountPart(Count(commit, "structures_rebuilt"), "rebuilt", "rebuilt"),
          CountPart(Count(commit, "structures_refit"), "refit", "refit"),
          CountPart(Count(commit, "structures_kept"), "kept", "kept"),
          DurationPart(TimeOf(commit, "structures_seconds")),
      }));
  lines.Add(
      2, "TLAS",
      Joined({
          CountPart(Count(commit, "tlas_instances"), "instance", "instances"),
          DurationPart(TimeOf(commit, "tlas_seconds")),
      }));
}

// Adds the device `device` of the render node `node`, in the frame that
// `report` reports. The line of its wait gives the share of the render node's
// time on the frame. The mark goes by the share of the frame's render, the only
// time in which a device waits.
void AddDevice(Lines& lines, const Value& report, const Value& node,
               const Value& device) {
  const std::string_view fit = Text(device, "fit");
  lines.Add(
      1,
      std::format(
          "Device {} ({}): {}", Text(device, "name"), Text(device, "kind"),
          lines.Mark(std::string(fit == "sat_out" ? "sat out" : fit),
                     fit == "fits" ? Attention::kNormal : Attention::kMarked)));
  if (const Value* const commit = Child(device, "commit")) {
    AddDeviceCommit(lines, *commit);
  }
  lines.Add(2, "passes", BatchesLine(device));
  if (const auto rays = DeviceRaysOf(device, Elements(report, "products"))) {
    lines.Add(2, "rays",
              std::format("{} ({})", RaysText(*rays), RaySharesText(*rays)));
  }
  if (Count(device, "dropped_samples").value_or(0) > 0) {
    lines.Add(2, "dropped samples",
              NumberPart(Count(device, "dropped_samples")));
  }
  if (const auto waiting = TimeOf(device, "waiting_seconds")) {
    const Seconds node_time = TimeOf(node, "seconds").value_or(Seconds());
    lines.Add(2, "waiting",
              lines.Mark(std::format("{} ({})", Duration(*waiting),
                                     Percentage(*waiting, node_time)),
                         WaitingOf(waiting, TimeOf(report, "render_seconds"))));
  }
  if (const Throttle throttle = ThrottleOf(device); throttle.IsThrottled()) {
    lines.Add(2, "throttled",
              lines.Mark(ThrottleText(throttle), AttentionOf(throttle)));
  }
}

// The file system of a render node's scene: its type, then its kind
// ("virtiofs, other mount"). It is empty on a local disk.
std::string SceneFileSystemText(const Value& node) {
  const std::string_view type = Text(node, "scene_file_system");
  const std::string_view kind = Text(node, "scene_file_system_kind");
  return type.empty() || kind.empty() ? std::string(type)
                                      : std::format("{}, {} mount", type, kind);
}

// Adds a render node's memory as its devices commit: its RSS, its host
// copies, and the part of the RSS that no figure counts. Then the host
// copies by kind. Left out of a report that has no RSS.
void AddRenderNodeMemory(Lines& lines, const Value& node) {
  const std::optional<base::quantity::Bytes> rss = Size(node, "rss_bytes");
  if (!rss.has_value() || *rss == base::quantity::Bytes()) {
    return;
  }
  const Value* const UMBRA_NULLABLE sync = Child(node, "sync");
  const base::quantity::Bytes uncounted =
      Size(node, "uncounted_bytes").value_or(base::quantity::Bytes());
  lines.Add(
      1, "memory",
      Joined({
          BytesPart(rss, "RSS"),
          sync == nullptr
              ? std::string()
              : BytesPart(Size(*sync, "host_copy_bytes"), "host copies"),
          std::format("{} uncounted ({:.0})", uncounted,
                      base::quantity::ShareOf(uncounted.Value(), rss->Value())),
      }));
  if (sync != nullptr) {
    lines.Add(2, "host copies", KindsText(Child(*sync, "host_copies")));
  }
}

// Adds what a render node measured of its own work on the frame that `report`
// reports.
void AddRenderNodeWork(Lines& lines, const Value& report, const Value& node) {
  lines.Add(1, "film wait",
            lines.Mark(DurationPart(TimeOf(node, "film_wait_seconds")),
                       HintOnNode(report, node, "network-buffer")));
  lines.Add(1, "aside wait", DurationPart(TimeOf(node, "aside_wait_seconds")));
  lines.Add(1, "time", DurationPart(TimeOf(node, "seconds")));
  if (const Value* const load = Child(node, "load")) {
    AddLoad(lines, *load, HintOnNode(report, node, "load-io"));
  }
  if (const auto compile = TimeOf(node, "compile_seconds")) {
    lines.Add(1, "compile",
              std::format("{}, before the first frame", Duration(*compile)));
  }
  if (const Value* const sync = Child(node, "sync")) {
    AddSync(lines, *sync);
  }
  lines.Add(1, "commit", DurationPart(TimeOf(node, "commit_seconds")));
  lines.Add(1, "peak RSS", BytesPart(Size(node, "peak_rss_bytes")));
  AddRenderNodeMemory(lines, node);
  if (const Value* const system = Child(node, "system")) {
    lines.Add(1, "system", SystemLine(lines, report, node, *system));
  }
  lines.Add(1, "scene file system", SceneFileSystemText(node));
  for (const Value& device : Elements(node, "devices")) {
    AddDevice(lines, report, node, device);
  }
}

// Adds a render node and its devices, in the frame that `report` reports.
void AddRenderNode(Lines& lines, const Value& report, const Value& node) {
  lines.Add(0, RenderNodeHeading(lines, node));
  const bool lost = Find(node, "lost") != nullptr;
  AddRenderNodeFilms(lines, report, node,
                     lost ? std::nullopt : TimeOf(report, "render_seconds"));
  if (!lost) {
    AddRenderNodeWork(lines, report, node);
  }
}

// The render node of `report` whose number is `number`. Fails with
// kInvalidArgument, naming the render nodes there are, when none is.
std::expected<const Value*, Error> RenderNodeOf(const Value& report,
                                                std::uint64_t number) {
  std::string numbers;
  for (const Value& node : Elements(report, "render_nodes")) {
    const std::uint64_t found = Count(node, "number").value_or(0);
    if (found == number) {
      return &node;
    }
    numbers += std::format("{}{}", numbers.empty() ? "" : ", ", found);
  }
  return std::unexpected(
      Error(ErrorCode::kInvalidArgument,
            std::format("stats: frame {} has no render node {}; it has {}",
                        FrameName(report), number,
                        numbers.empty() ? std::string("none") : numbers)));
}

// The run's figures summed over its frames.
struct Totals {
  // The frames.
  std::uint64_t frames = 0;
  // Their times, summed: whole, render, denoise and write.
  Seconds whole{};
  // See whole.
  Seconds render{};
  // See whole.
  ProductTimes products;
  // The frame that took longest, and the one at which the coordinator node's
  // peak memory was largest.
  const Value* UMBRA_NULLABLE slowest = nullptr;
  // See slowest.
  const Value* UMBRA_NULLABLE largest = nullptr;
  // The IO of the frames, summed.
  FrameIo io;
  // The checkpoints of the frames, summed.
  Checkpoints checkpoints;
  // The rays of the frames, summed over their render times. Empty when no
  // frame holds rays.
  std::optional<Rays> rays;
  // The compiles of the render nodes' programs before their first frames,
  // summed, and how many render nodes compiled.
  Seconds compile{};
  std::uint64_t compiled = 0;
};

// Adds to `totals` the compiles of the render nodes of the frame that `report`
// reports.
void AddCompiles(Totals& totals, const Value& report) {
  for (const Value& node : Elements(report, "render_nodes")) {
    if (const auto compile = TimeOf(node, "compile_seconds")) {
      totals.compile += *compile;
      ++totals.compiled;
    }
  }
}

// Sums the times of `frames`, and finds their slowest and largest.
Totals TotalsOf(std::span<const FrameFile> frames) {
  Totals totals;
  for (const FrameFile& frame : frames) {
    const Value& report = frame.report;
    const Seconds whole = TimeOf(report, "seconds").value_or(Seconds());
    const ProductTimes times = ProductTimesOf(report);
    ++totals.frames;
    totals.whole += whole;
    totals.render += TimeOf(report, "render_seconds").value_or(Seconds());
    totals.products.denoise += times.denoise;
    totals.products.denoised += times.denoised;
    totals.products.write += times.write;
    Accumulate(totals.io, FrameIoOf(report));
    Accumulate(totals.checkpoints, CheckpointsOf(report));
    if (const auto rays = FrameRaysOf(report)) {
      totals.rays = totals.rays.value_or(Rays()) += *rays;
    }
    AddCompiles(totals, report);
    if (totals.slowest == nullptr ||
        whole > TimeOf(*totals.slowest, "seconds").value_or(Seconds())) {
      totals.slowest = &report;
    }
    if (totals.largest == nullptr ||
        Size(report, "peak_rss_bytes").value_or(base::quantity::Bytes()) >
            Size(*totals.largest, "peak_rss_bytes")
                .value_or(base::quantity::Bytes())) {
      totals.largest = &report;
    }
  }
  return totals;
}

// Adds the run's IO: its loads', its writes', its checkpoints', and its films'
// over the render's time.
void AddTotalIo(Lines& lines, const Totals& totals) {
  lines.Add(1, "load IO", IoLine(lines, totals.io.load, std::nullopt));
  lines.Add(1, "write IO", IoLine(lines, totals.io.write, std::nullopt));
  lines.Add(1, "checkpoints", CheckpointsLine(lines, totals.checkpoints));
  lines.Add(1, "films",
            Joined({
                BytesPart(totals.io.received_bytes, "received"),
                BytesRatePart(totals.io.received_bytes, totals.render),
            }));
}

// A phase's total time, its share of the run, and its mean per frame.
std::string PhaseTotal(Seconds phase, const Totals& totals) {
  return std::format(
      "{} ({}), {} per frame", Duration(phase), Percentage(phase, totals.whole),
      Duration(phase /
               static_cast<double>(std::max<std::uint64_t>(totals.frames, 1))));
}

// A frame over this many times the median frame time is an outlier.
constexpr double kOutlierRatio = 1.5;

// The most outliers named. The rest are counted.
constexpr std::size_t kOutliersNamed = 8;

// The time `name` of each frame of `frames`, in their order. A frame
// without it counts no time.
std::vector<Seconds> TimesOf(std::span<const FrameFile> frames,
                             std::string_view name) {
  std::vector<Seconds> times;
  times.reserve(frames.size());
  for (const FrameFile& frame : frames) {
    times.push_back(TimeOf(frame.report, name).value_or(Seconds()));
  }
  return times;
}

// Adds how `times` spread over the frames, then their sparkline.
void AddSpread(Lines& lines, std::string_view label,
               std::span<const Seconds> times) {
  const Spread spread = SpreadOf(times);
  lines.Add(1, label,
            std::format("median {}, 95th percentile {}, {} to {}",
                        Duration(spread.median), Duration(spread.percentile_95),
                        Duration(spread.least), Duration(spread.most)));
  lines.Add(2, Sparkline(times));
}

// The frames of `frames` whose time, in `times`, is over kOutlierRatio
// times the median: "12, 31", "none", or the first kOutliersNamed and how
// many more.
std::string OutliersText(std::span<const FrameFile> frames,
                         std::span<const Seconds> times) {
  const Seconds limit = kOutlierRatio * SpreadOf(times).median;
  std::vector<std::string> names;
  for (const auto& [frame, time] : std::views::zip(frames, times)) {
    if (time > limit) {
      names.emplace_back(FrameName(frame.report));
    }
  }
  std::string text = names.empty() ? std::string("none") : std::string();
  for (std::size_t name = 0; name < std::min(names.size(), kOutliersNamed);
       ++name) {
    text += name == 0 ? names.at(name) : ", " + names.at(name);
  }
  if (names.size() > kOutliersNamed) {
    text += std::format(" and {} more", names.size() - kOutliersNamed);
  }
  return text;
}

// Adds the spread of the frames' times and of their render times, and the
// frames whose time stands out.
void AddFrameSpreads(Lines& lines, std::span<const FrameFile> frames) {
  const std::vector<Seconds> wholes = TimesOf(frames, "seconds");
  AddSpread(lines, "frame time", wholes);
  AddSpread(lines, "render time", TimesOf(frames, "render_seconds"));
  lines.Add(1, std::format("frames over {}× the median", kOutlierRatio),
            OutliersText(frames, wholes));
}

// The runs of `not_completed`, each with the frames it has written:
// "25-48 (12 of 24 frames)", separated by commas.
std::string NotCompletedText(std::span<const RunNotCompleted> not_completed) {
  std::string text;
  for (const RunNotCompleted& run : not_completed) {
    text += std::format("{}{} ({} of {})", text.empty() ? "" : ", ", run.name,
                        run.written.Value(),
                        Counted(run.frames.Value(), "frame", "frames"));
  }
  return text;
}

// Adds the run's totals: its time by phase, the spread of its frames'
// times, its slowest frame and its largest peak memory. A line under the
// frames' heading names the runs of `not_completed`.
void AddTotals(Lines& lines, std::span<const FrameFile> frames,
               std::span<const RunNotCompleted> not_completed) {
  const Totals totals = TotalsOf(frames);
  lines.Add(0, std::format("Frames {} to {}: {} in {}",
                           FrameName(frames.front().report),
                           FrameName(frames.back().report),
                           Counted(totals.frames, "frame", "frames"),
                           Duration(totals.whole)));
  lines.Add(1, "runs not completed", NotCompletedText(not_completed));
  const std::string guided = GuidedFramesText(frames);
  if (!guided.empty()) {
    lines.Add(1, "learning", PhaseTotal(LearningOf(frames), totals));
  }
  lines.Add(1, "render", PhaseTotal(totals.render, totals));
  lines.Add(1, "guided", guided);
  if (totals.products.denoised > 0) {
    lines.Add(1, "denoise", PhaseTotal(totals.products.denoise, totals));
  }
  lines.Add(1, "write", PhaseTotal(totals.products.write, totals));
  if (totals.compiled > 0) {
    lines.Add(
        1, "compile",
        std::format("{}, {} before their first frame", Duration(totals.compile),
                    Counted(totals.compiled, "render node", "render nodes")));
  }
  if (totals.rays.has_value()) {
    lines.Add(1, "rays", RaysText(*totals.rays));
  }
  AddFrameSpreads(lines, frames);
  if (totals.slowest != nullptr) {
    lines.Add(1, "slowest frame",
              std::format("{}, {}", FrameName(*totals.slowest),
                          DurationPart(TimeOf(*totals.slowest, "seconds"))));
  }
  if (totals.largest != nullptr) {
    lines.Add(1, "peak RSS",
              std::format("{}, coordinator node, frame {}",
                          BytesPart(Size(*totals.largest, "peak_rss_bytes")),
                          FrameName(*totals.largest)));
  }
  AddTotalIo(lines, totals);
}

}  // namespace

std::expected<std::string, Error> FrameText(const Value& report,
                                            std::optional<std::uint64_t> node,
                                            MarkStyle marks) {
  Lines lines(marks);
  lines.Add(0, RunLine(report));
  if (node.has_value()) {
    const auto chosen = RenderNodeOf(report, *node);
    if (!chosen.has_value()) {
      return std::unexpected(chosen.error());
    }
    lines.Add(0, std::format("Frame {}: {}", FrameName(report),
                             DurationPart(TimeOf(report, "seconds"))));
    AddRenderNode(lines, report, **chosen);
    return lines.Take();
  }
  AddFrameFigures(lines, report);
  AddGuiding(lines, report);
  for (const Value& product : Elements(report, "products")) {
    AddProduct(lines, report, product);
  }
  for (const Value& render_node : Elements(report, "render_nodes")) {
    AddRenderNode(lines, report, render_node);
  }
  const std::array<const Value*, 1> reports = {&report};
  AddHints(lines, reports);
  return lines.Take();
}

std::string RunText(std::span<const FrameFile> frames,
                    std::span<const RunNotCompleted> not_completed,
                    MarkStyle marks) {
  Lines lines(marks);
  lines.Add(0, RunLine(frames.front().report));
  AddTotals(lines, frames, not_completed);
  std::vector<const Value*> reports;
  reports.reserve(frames.size());
  for (const FrameFile& frame : frames) {
    reports.push_back(&frame.report);
  }
  AddHints(lines, reports);
  return lines.Take();
}

Value JoinedReport(std::span<const FrameFile> frames) {
  const Totals totals = TotalsOf(frames);
  Array reports;
  reports.reserve(frames.size());
  for (const FrameFile& frame : frames) {
    reports.push_back(frame.report);
  }
  const Value peak = totals.largest == nullptr
                         ? Value()
                         : Value(Size(*totals.largest, "peak_rss_bytes")
                                     .value_or(base::quantity::Bytes()));
  Object sums{
      {.name = "frames", .value = totals.frames},
      {.name = "seconds", .value = totals.whole.count()},
      {.name = "render_seconds", .value = totals.render.count()},
      {.name = "denoise_seconds", .value = totals.products.denoise.count()},
      {.name = "write_seconds", .value = totals.products.write.count()},
  };
  if (totals.rays.has_value()) {
    sums.push_back({.name = "rays_camera", .value = totals.rays->camera});
    sums.push_back({.name = "rays_bounce", .value = totals.rays->bounce});
    sums.push_back({.name = "rays_shadow", .value = totals.rays->shadow});
  }
  sums.push_back({.name = "peak_rss_bytes", .value = peak});
  for (Member& member : IoMembers(totals.io)) {
    sums.push_back(std::move(member));
  }
  return Object{
      {.name = "frames", .value = std::move(reports)},
      {.name = "totals", .value = std::move(sums)},
  };
}

}  // namespace umbra::stats
