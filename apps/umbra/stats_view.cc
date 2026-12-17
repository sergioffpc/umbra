// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra stats` lays out the figures of a run's stats files. See
// apps/umbra/stats_view.h for what it shows, and apps/umbra/diagnostics.md
// for what each field means. The text is laid out section by section. Each
// line is built from the fields it needs, and is left out when they are
// absent.

#include "stats_view.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "stats_files.h"
#include "umbra/core/error.h"
#include "umbra/core/number_format.h"
#include "umbra/core/plural.h"
#include "umbra/core/safety.h"
#include "umbra/ext/json/json.h"
#include "umbra/render/hints.h"

namespace umbra::stats {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;
using ::umbra::ext::json::Array;
using ::umbra::ext::json::Find;
using ::umbra::ext::json::Member;
using ::umbra::ext::json::Object;
using ::umbra::ext::json::Value;

// The JSON fields, read. Each takes the object and the member's name, and
// gives nothing when the member is absent, null, or of another kind.

// `value` as a number, whichever kind of number it holds.
std::optional<double> AsNumber(const Value& value) {
  const Value::Data& data = value.data();
  if (const auto* const whole = std::get_if<std::uint64_t>(&data)) {
    return static_cast<double>(*whole);
  }
  if (const auto* const signed_whole = std::get_if<std::int64_t>(&data)) {
    return static_cast<double>(*signed_whole);
  }
  if (const auto* const number = std::get_if<double>(&data)) {
    return *number;
  }
  return std::nullopt;
}

// The number of the member `name` of `object`.
std::optional<double> Number(const Value& object, std::string_view name) {
  const Value* const member = Find(object, name);
  return member == nullptr ? std::nullopt : AsNumber(*member);
}

// The count of the member `name` of `object`: a whole number that is not
// negative.
std::optional<std::uint64_t> Count(const Value& object, std::string_view name) {
  const Value* const member = Find(object, name);
  if (member == nullptr) {
    return std::nullopt;
  }
  if (const auto* const whole = std::get_if<std::uint64_t>(&member->data())) {
    return *whole;
  }
  return std::nullopt;
}

// The string of the member `name` of `object`, or empty.
std::string_view Text(const Value& object, std::string_view name) {
  const Value* const member = Find(object, name);
  const auto* const text =
      member == nullptr ? nullptr : std::get_if<std::string>(&member->data());
  return text == nullptr ? std::string_view() : std::string_view(*text);
}

// The elements of the array `name` of `object`, or none.
std::span<const Value> Elements(const Value& object, std::string_view name) {
  const Value* const member = Find(object, name);
  const auto* const elements =
      member == nullptr ? nullptr : std::get_if<Array>(&member->data());
  return elements == nullptr ? std::span<const Value>()
                             : std::span<const Value>(*elements);
}

// The object `name` of `object`, or null when it is absent or not an
// object.
const Value* UMBRA_NULLABLE Child(const Value& object, std::string_view name) {
  const Value* const member = Find(object, name);
  return member != nullptr && std::holds_alternative<Object>(member->data())
             ? member
             : nullptr;
}

// The numbers, as the log writes them.

// A time in seconds.
std::string Duration(double seconds) {
  return core::FormatDuration(std::chrono::duration<double>(seconds));
}

// `part` as a whole percentage of `whole`, or 0% of nothing.
std::string Percent(double part, double whole) {
  return std::format("{:.0f}%", whole > 0.0 ? 100.0 * part / whole : 0.0);
}

// A count of `singular` or `plural` things: "1 layer", "35 prims".
std::string Counted(std::uint64_t count, std::string_view singular,
                    std::string_view plural) {
  return std::format("{} {}", core::FormatCount(count),
                     core::Plural(count, singular, plural));
}

// The parts of a line, joined by commas. Empty parts are left out.
std::string Joined(std::initializer_list<std::string> parts) {
  std::string line;
  for (const std::string& part : parts) {
    if (!part.empty()) {
      line += line.empty() ? part : ", " + part;
    }
  }
  return line;
}

// The part of a line that `count` makes, or empty without it.
std::string CountPart(std::optional<std::uint64_t> count,
                      std::string_view singular, std::string_view plural) {
  return count.has_value() ? Counted(*count, singular, plural) : std::string();
}

// The part of a line that a bare count makes, or empty without it.
std::string NumberPart(std::optional<std::uint64_t> count) {
  return count.has_value() ? core::FormatCount(*count) : std::string();
}

// The part of a line that a time makes, after `label` when there is one.
std::string DurationPart(std::optional<double> seconds,
                         std::string_view label = {}) {
  if (!seconds.has_value()) {
    return {};
  }
  return label.empty() ? Duration(*seconds)
                       : std::format("{} {}", label, Duration(*seconds));
}

// The part of a line that a size makes, before `label` when there is one.
std::string BytesPart(std::optional<std::uint64_t> bytes,
                      std::string_view label = {}) {
  if (!bytes.has_value()) {
    return {};
  }
  return label.empty() ? core::FormatBytes(*bytes)
                       : std::format("{} {}", core::FormatBytes(*bytes), label);
}

// The text being laid out, one line at a time.
class Lines {
 public:
  // Adds `line` at `depth`, two spaces a level. An empty line is left out.
  void Add(int depth, std::string_view line) {
    if (line.empty()) {
      return;
    }
    text_.append(2 * static_cast<std::size_t>(depth), ' ');
    text_ += line;
    text_ += '\n';
  }

  // Adds "<label>: <value>" at `depth`, unless `value` is empty.
  void Add(int depth, std::string_view label, std::string_view value) {
    if (!value.empty()) {
      Add(depth, std::format("{}: {}", label, value));
    }
  }

  // The text laid out so far.
  [[nodiscard]] std::string Take() { return std::move(text_); }

 private:
  // See Take.
  std::string text_;
};

// The run that `report` measured: its scene, its settings and its build.
std::string RunLine(const Value& report) {
  const Value* const run = Child(report, "run");
  if (run == nullptr) {
    return "Run: unknown";
  }
  const std::string_view commit = Text(*run, "commit");
  return std::format(
      "Run: {}, {}, umbra {}{}", Text(*run, "scene"), Text(*run, "settings"),
      Text(*run, "umbra"),
      commit.empty() ? std::string() : std::format(" ({})", commit));
}

// The denoise and the write of a frame's products, summed.
struct ProductTimes {
  // The time of the products' denoises.
  double denoise = 0.0;
  // The products that denoise.
  std::uint64_t denoised = 0;
  // The time of the products' writes.
  double write = 0.0;
};

// The denoise and the write of `report`'s products, summed.
ProductTimes ProductTimesOf(const Value& report) {
  ProductTimes times;
  for (const Value& product : Elements(report, "products")) {
    if (const Value* const denoise = Child(product, "denoise")) {
      times.denoise += Number(*denoise, "seconds").value_or(0.0);
      ++times.denoised;
    }
    if (const Value* const write = Child(product, "write")) {
      times.write += Number(*write, "seconds").value_or(0.0);
    }
  }
  return times;
}

// Adds the frame's heading, and its time split by phase.
void AddFrameTimes(Lines& lines, const Value& report) {
  const double seconds = Number(report, "seconds").value_or(0.0);
  const double render = Number(report, "render_seconds").value_or(0.0);
  const ProductTimes times = ProductTimesOf(report);
  lines.Add(0,
            std::format("Frame {}: {}", FrameName(report), Duration(seconds)));
  lines.Add(1, "render",
            std::format("{} ({})", Duration(render), Percent(render, seconds)));
  if (times.denoised > 0) {
    lines.Add(1, "denoise",
              std::format("{} ({})", Duration(times.denoise),
                          Percent(times.denoise, seconds)));
  }
  lines.Add(1, "write",
            std::format("{} ({})", Duration(times.write),
                        Percent(times.write, seconds)));
  lines.Add(
      1, "peak RSS",
      Joined({
          BytesPart(Count(report, "peak_rss_bytes")),
          Count(report, "peak_rss_bytes").has_value() ? "coordinator" : "",
      }));
}

// The IO of a load or a write: its time blocked on IO, its page faults
// that read the disk, and the bytes it read and wrote.
std::string IoLine(const Value& phase) {
  return Joined({
      DurationPart(Number(phase, "blocked_seconds"), "blocked"),
      CountPart(Count(phase, "major_faults"), "major fault", "major faults"),
      BytesPart(Count(phase, "read_bytes"), "read"),
      BytesPart(Count(phase, "written_bytes"), "written"),
  });
}

// Adds the write of a product: its time, its file, and its IO.
void AddWrite(Lines& lines, const Value& write) {
  lines.Add(1, "write",
            Joined({
                DurationPart(Number(write, "seconds")),
                BytesPart(Count(write, "bytes")),
                CountPart(Count(write, "vars"), "var", "vars"),
                CountPart(Count(write, "channels"), "channel", "channels"),
                std::string(Text(write, "compression")),
            }));
  lines.Add(1, "write IO", IoLine(write));
}

// Adds a product: its pixels, its render, its denoise and its write.
void AddProduct(Lines& lines, const Value& product) {
  lines.Add(0, std::format("Product {}", Text(product, "file")));
  lines.Add(1, "pixels", NumberPart(Count(product, "pixels")));
  if (const Value* const render = Child(product, "render")) {
    lines.Add(1, "samples per pixel",
              NumberPart(Count(*render, "samples_per_pixel")));
    lines.Add(1, "films", NumberPart(Count(*render, "films")));
  }
  if (const Value* const denoise = Child(product, "denoise")) {
    lines.Add(1, "denoise",
              Joined({
                  DurationPart(Number(*denoise, "seconds")),
                  std::string(Text(*denoise, "device")),
              }));
  }
  if (const Value* const write = Child(product, "write")) {
    AddWrite(lines, *write);
  }
}

// The heading of a render node: its number and host, and why it left or
// was lost.
std::string RenderNodeHeading(const Value& node) {
  std::string heading =
      std::format("Render node {} ({})", Count(node, "number").value_or(0),
                  Text(node, "host"));
  if (Find(node, "lost") != nullptr) {
    heading += std::format(", lost: {}", Text(node, "reason"));
  }
  if (const std::string_view left = Text(node, "left"); !left.empty()) {
    heading += std::format(", left: {}", left);
  }
  return heading;
}

// Adds what the coordinator measured of a render node: its passes, and its
// partial films. A lost render node has these alone.
void AddRenderNodeFilms(Lines& lines, const Value& node) {
  const std::optional<double> rate = Number(node, "rate");
  lines.Add(
      1, "passes",
      Joined({
          NumberPart(Count(node, "passes")),
          rate.has_value() ? core::FormatRate(*rate, "passes") : std::string(),
      }));
  if (Count(node, "passes_returned").value_or(0) > 0) {
    lines.Add(1, "returned",
              CountPart(Count(node, "passes_returned"), "pass", "passes"));
  }
  lines.Add(1, "films",
            Joined({
                CountPart(Count(node, "films"), "film", "films"),
                BytesPart(Count(node, "received_bytes"), "received"),
                DurationPart(Number(node, "film_interval_seconds"), "every"),
                DurationPart(Number(node, "film_seconds"), "cost"),
            }));
}

// Adds the load of the stage by a render node, with its IO.
void AddLoad(Lines& lines, const Value& load) {
  lines.Add(1, "load",
            Joined({
                DurationPart(Number(load, "seconds")),
                CountPart(Count(load, "layers"), "layer", "layers"),
                CountPart(Count(load, "prims"), "prim", "prims"),
                BytesPart(Count(load, "layer_bytes")),
                Count(load, "fileless_layers").value_or(0) > 0
                    ? CountPart(Count(load, "fileless_layers"),
                                "fileless layer", "fileless layers")
                    : std::string(),
            }));
  lines.Add(1, "load IO", IoLine(load));
}

// Adds the dicing of a render node's subdivided meshes, when it diced any.
void AddDicing(Lines& lines, const Value& dicing) {
  if (Count(dicing, "meshes").value_or(0) == 0) {
    return;
  }
  lines.Add(2, "dicing",
            Joined({
                CountPart(Count(dicing, "meshes"), "mesh", "meshes"),
                DurationPart(Number(dicing, "seconds")),
                DurationPart(Number(dicing, "cpu_seconds"), "CPU"),
                BytesPart(Count(dicing, "cage_triangles"), "cage triangles"),
                CountPart(Count(dicing, "triangles"), "triangle", "triangles"),
            }));
}

// Adds the prims that a render node synced, by type. A type with no prim
// synced is left out.
void AddPrimTypes(Lines& lines, const Value& types) {
  for (const Member& type : std::get<Object>(types.data())) {
    if (Count(type.value, "prims").value_or(0) > 0) {
      lines.Add(2, type.name,
                Joined({
                    CountPart(Count(type.value, "prims"), "prim", "prims"),
                    DurationPart(Number(type.value, "work_seconds")),
                }));
    }
  }
}

// Adds the sync of a render node, its prims by type, and its dicing.
void AddSync(Lines& lines, const Value& sync) {
  lines.Add(1, "sync",
            Joined({
                DurationPart(Number(sync, "seconds")),
                CountPart(Count(sync, "prims"), "prim", "prims"),
                CountPart(Count(sync, "triangles"), "triangle", "triangles"),
                BytesPart(Count(sync, "host_copy_bytes"), "copied"),
            }));
  if (const Value* const types = Child(sync, "prim_types")) {
    AddPrimTypes(lines, *types);
  }
  if (const Value* const dicing = Child(sync, "dicing")) {
    AddDicing(lines, *dicing);
  }
}

// The machine of a render node over the frame: its CPUs and limits, and
// what held it back.
std::string SystemLine(const Value& system) {
  const std::optional<double> cpu_limit = Number(system, "cpu_limit");
  return Joined({
      CountPart(Count(system, "cpus"), "CPU", "CPUs"),
      cpu_limit.has_value() ? std::format("CPU limit {:.1f}", *cpu_limit)
                            : std::string(),
      BytesPart(Count(system, "memory_limit_bytes"), "memory limit"),
      Count(system, "memory_limit_reached").value_or(0) > 0
          ? CountPart(Count(system, "memory_limit_reached"),
                      "memory limit reached", "memory limits reached")
          : std::string(),
      CountPart(Count(system, "major_faults"), "major fault", "major faults"),
      DurationPart(Number(system, "memory_stalled_seconds"), "memory stalled"),
      DurationPart(Number(system, "throttled_seconds"), "throttled"),
  });
}

// The time of a device's batches, as "<passes> in <batches> batches, <time>
// each". The mean time of a batch is over all of the device's products.
std::string BatchesLine(const Value& device) {
  std::uint64_t batches = 0;
  double seconds = 0.0;
  for (const Value& product : Elements(device, "products")) {
    const std::uint64_t taken = Count(product, "batches").value_or(0);
    batches += taken;
    seconds += static_cast<double>(taken) *
               Number(product, "batch_seconds").value_or(0.0);
  }
  return Joined({
      std::format("{} in {}",
                  CountPart(Count(device, "passes"), "pass", "passes"),
                  Counted(batches, "batch", "batches")),
      batches > 0 ? DurationPart(seconds / static_cast<double>(batches), "each")
                  : std::string(),
  });
}

// Adds a device's commit: its time and memory, its acceleration
// structures, and its TLAS.
void AddDeviceCommit(Lines& lines, const Value& commit) {
  lines.Add(2, "commit",
            Joined({
                DurationPart(Number(commit, "seconds")),
                BytesPart(Count(commit, "held_bytes"), "held"),
                BytesPart(Count(commit, "copied_bytes"), "copied"),
                DurationPart(Number(commit, "copy_seconds"), "copy"),
            }));
  lines.Add(
      2, "structures",
      Joined({
          CountPart(Count(commit, "structures_rebuilt"), "rebuilt", "rebuilt"),
          CountPart(Count(commit, "structures_refit"), "refit", "refit"),
          CountPart(Count(commit, "structures_kept"), "kept", "kept"),
          DurationPart(Number(commit, "structures_seconds")),
      }));
  lines.Add(
      2, "TLAS",
      Joined({
          CountPart(Count(commit, "tlas_instances"), "instance", "instances"),
          DurationPart(Number(commit, "tlas_seconds")),
      }));
}

// Adds a device of a render node whose time on the frame is
// `node_seconds`.
void AddDevice(Lines& lines, const Value& device, double node_seconds) {
  const std::string_view fit = Text(device, "fit");
  lines.Add(
      1, std::format("Device {} ({}): {}", Text(device, "name"),
                     Text(device, "kind"), fit == "sat_out" ? "sat out" : fit));
  if (const Value* const commit = Child(device, "commit")) {
    AddDeviceCommit(lines, *commit);
  }
  lines.Add(2, "passes", BatchesLine(device));
  if (Count(device, "dropped_samples").value_or(0) > 0) {
    lines.Add(2, "dropped samples",
              NumberPart(Count(device, "dropped_samples")));
  }
  if (const auto waiting = Number(device, "waiting_seconds")) {
    lines.Add(2, "waiting",
              std::format("{} ({})", Duration(*waiting),
                          Percent(*waiting, node_seconds)));
  }
}

// Adds what a render node measured of its own work on the frame.
void AddRenderNodeWork(Lines& lines, const Value& node) {
  lines.Add(1, "film wait", DurationPart(Number(node, "film_wait_seconds")));
  lines.Add(1, "time", DurationPart(Number(node, "seconds")));
  if (const Value* const load = Child(node, "load")) {
    AddLoad(lines, *load);
  }
  if (const Value* const sync = Child(node, "sync")) {
    AddSync(lines, *sync);
  }
  lines.Add(1, "commit", DurationPart(Number(node, "commit_seconds")));
  lines.Add(1, "peak RSS", BytesPart(Count(node, "peak_rss_bytes")));
  if (const Value* const system = Child(node, "system")) {
    lines.Add(1, "system", SystemLine(*system));
  }
  lines.Add(1, "scene file system", Text(node, "scene_file_system"));
  const double seconds = Number(node, "seconds").value_or(0.0);
  for (const Value& device : Elements(node, "devices")) {
    AddDevice(lines, device, seconds);
  }
}

// Adds a render node and its devices.
void AddRenderNode(Lines& lines, const Value& node) {
  lines.Add(0, RenderNodeHeading(node));
  AddRenderNodeFilms(lines, node);
  if (Find(node, "lost") == nullptr) {
    AddRenderNodeWork(lines, node);
  }
}

// The hint of a report's `hints` entry, as the log writes it.
std::string HintText(const Value& hint) {
  return render::HintLine({
      .rule = std::string(Text(hint, "rule")),
      .render_node = std::string(Text(hint, "render_node")),
      .figures = {},
      .finding = std::string(Text(hint, "finding")),
      .remedy = std::string(Text(hint, "remedy")),
  });
}

// The hints of `reports`, as the log writes them, in the order they fired.
std::vector<std::string> HintTexts(std::span<const Value* const> reports) {
  std::vector<std::string> texts;
  for (const Value* const report : reports) {
    for (const Value& hint : Elements(*report, "hints")) {
      texts.push_back(HintText(hint));
    }
  }
  return texts;
}

// Adds the hints of `reports`, each once, in the order they first fired.
void AddHints(Lines& lines, std::span<const Value* const> reports) {
  std::vector<std::string> shown;
  for (std::string& text : HintTexts(reports)) {
    if (!std::ranges::contains(shown, text)) {
      lines.Add(0, text);
      shown.push_back(std::move(text));
    }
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
  double seconds = 0.0;
  // See seconds.
  double render = 0.0;
  // See seconds.
  ProductTimes products;
  // The frame that took longest, and the one at which the coordinator's
  // peak memory was largest.
  const Value* UMBRA_NULLABLE slowest = nullptr;
  // See slowest.
  const Value* UMBRA_NULLABLE largest = nullptr;
};

// Sums the times of `frames`, and finds their slowest and largest.
Totals TotalsOf(std::span<const FrameFile> frames) {
  Totals totals;
  for (const FrameFile& frame : frames) {
    const Value& report = frame.report;
    const double seconds = Number(report, "seconds").value_or(0.0);
    const ProductTimes times = ProductTimesOf(report);
    ++totals.frames;
    totals.seconds += seconds;
    totals.render += Number(report, "render_seconds").value_or(0.0);
    totals.products.denoise += times.denoise;
    totals.products.denoised += times.denoised;
    totals.products.write += times.write;
    if (totals.slowest == nullptr ||
        seconds > Number(*totals.slowest, "seconds").value_or(0.0)) {
      totals.slowest = &report;
    }
    if (totals.largest == nullptr ||
        Count(report, "peak_rss_bytes").value_or(0) >
            Count(*totals.largest, "peak_rss_bytes").value_or(0)) {
      totals.largest = &report;
    }
  }
  return totals;
}

// A phase's total time, its share of the run, and its mean a frame.
std::string PhaseTotal(double seconds, const Totals& totals) {
  return std::format(
      "{} ({}), {} a frame", Duration(seconds),
      Percent(seconds, totals.seconds),
      Duration(seconds /
               static_cast<double>(std::max<std::uint64_t>(totals.frames, 1))));
}

// Adds the run's totals: its time by phase, its slowest frame and its
// largest peak memory.
void AddTotals(Lines& lines, std::span<const FrameFile> frames) {
  const Totals totals = TotalsOf(frames);
  lines.Add(0, std::format("Frames {} to {}: {} in {}",
                           FrameName(frames.front().report),
                           FrameName(frames.back().report),
                           Counted(totals.frames, "frame", "frames"),
                           Duration(totals.seconds)));
  lines.Add(1, "render", PhaseTotal(totals.render, totals));
  if (totals.products.denoised > 0) {
    lines.Add(1, "denoise", PhaseTotal(totals.products.denoise, totals));
  }
  lines.Add(1, "write", PhaseTotal(totals.products.write, totals));
  if (totals.slowest != nullptr) {
    lines.Add(1, "slowest frame",
              std::format("{}, {}", FrameName(*totals.slowest),
                          DurationPart(Number(*totals.slowest, "seconds"))));
  }
  if (totals.largest != nullptr) {
    lines.Add(1, "peak RSS",
              std::format("{}, coordinator, frame {}",
                          BytesPart(Count(*totals.largest, "peak_rss_bytes")),
                          FrameName(*totals.largest)));
  }
}

}  // namespace

std::expected<std::string, Error> FrameText(const Value& report,
                                            std::optional<std::uint64_t> node) {
  Lines lines;
  lines.Add(0, RunLine(report));
  if (node.has_value()) {
    const auto chosen = RenderNodeOf(report, *node);
    if (!chosen.has_value()) {
      return std::unexpected(chosen.error());
    }
    lines.Add(0, std::format("Frame {}: {}", FrameName(report),
                             DurationPart(Number(report, "seconds"))));
    AddRenderNode(lines, **chosen);
    return lines.Take();
  }
  AddFrameTimes(lines, report);
  for (const Value& product : Elements(report, "products")) {
    AddProduct(lines, product);
  }
  for (const Value& render_node : Elements(report, "render_nodes")) {
    AddRenderNode(lines, render_node);
  }
  const std::array<const Value*, 1> reports = {&report};
  AddHints(lines, reports);
  return lines.Take();
}

std::string RunText(std::span<const FrameFile> frames) {
  Lines lines;
  lines.Add(0, RunLine(frames.front().report));
  AddTotals(lines, frames);
  std::vector<const Value*> reports;
  for (const FrameFile& frame : frames) {
    lines.Add(
        0,
        std::format(
            "Frame {}: {}", FrameName(frame.report),
            Joined({
                DurationPart(Number(frame.report, "seconds")),
                DurationPart(Number(frame.report, "render_seconds"), "render"),
            })));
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
  const Value peak =
      totals.largest == nullptr
          ? Value()
          : Value(Count(*totals.largest, "peak_rss_bytes").value_or(0));
  return Object{
      {.name = "frames", .value = std::move(reports)},
      {
          .name = "totals",
          .value =
              Object{
                  {.name = "frames", .value = totals.frames},
                  {.name = "seconds", .value = totals.seconds},
                  {.name = "render_seconds", .value = totals.render},
                  {.name = "denoise_seconds", .value = totals.products.denoise},
                  {.name = "write_seconds", .value = totals.products.write},
                  {.name = "peak_rss_bytes", .value = peak},
              },
      },
  };
}

}  // namespace umbra::stats
