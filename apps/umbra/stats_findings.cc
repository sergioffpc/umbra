// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the findings of a frame are drawn from its report and from the frames
// around it. What they are is in apps/umbra/stats_findings.h.
//
// 1. Read the section once into RunFigures: the median of the frames' dropped
//    samples, and the smallest step between two time codes.
// 2. For each frame, find its neighbors, those whose time code is one step
//    away.
// 3. Read the frame's report once into Findings: for each product, whether it
//    is black, almost black, or jumps from its neighbors; the devices whose
//    `fit` is `sat_out`; and the samples each device dropped.
// 4. Write them as a line of text, or as the array of the JSON.
//
// A member that is missing or null counts as no finding, so a report with no
// `lit_pixels` or `mean_luminance`, or with a render node that was lost, reads
// without an error.

#include "stats_findings.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "stats_fields.h"
#include "stats_files.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/time_code.h"

namespace umbra::stats {
namespace {

using ::umbra::base::bridge::json::Array;
using ::umbra::base::bridge::json::Object;
using ::umbra::base::bridge::json::Value;

// How much two steps between time codes may differ and still be the same:
// time codes are decimals, and their differences lose a little to rounding.
constexpr double kStepTolerance = 1e-6;

// A device of a frame: the host of its render node, and its name.
struct Device {
  std::string host;
  std::string name;
};

// A product almost black: its file, and the share of its pixels that are lit.
struct AlmostBlack {
  std::string file;
  double share = 0.0;
};

// Which way a product jumps from its neighbors.
enum class Direction : std::uint8_t { kBrighter, kDarker };

// A product that jumps: its file, its way, and how many times brighter or
// darker it is than the nearer of its two neighbors.
struct Jump {
  std::string file;
  Direction direction = Direction::kBrighter;
  double factor = 0.0;
};

// What the rules find in the report of one frame.
struct Findings {
  // The products of the frame that have a count of lit pixels.
  std::size_t counted = 0;
  // The render nodes of the frame.
  std::size_t render_nodes = 0;
  // The files of the products whose color is black.
  std::vector<std::string> black;
  // The products whose color is almost black.
  std::vector<AlmostBlack> almost_black;
  // The products that jump from their neighbors.
  std::vector<Jump> jumps;
  // The devices that sat the frame out.
  std::vector<Device> sat_out;
  // The samples dropped, every device's summed.
  std::uint64_t dropped = 0;
  // The device that dropped the most.
  Device most;
  // The samples that `most` dropped.
  std::uint64_t most_dropped = 0;
  // Whether the dropped samples are a finding: whether they are above 0 and,
  // with a median above 0, at least kDroppedOverMedian times it.
  enum class Named : std::uint8_t { kNo, kYes };
  // Whether the dropped samples are a finding.
  Named dropped_named = Named::kNo;
};

// Adds to `findings` the devices of `node`, a render node's entry.
void AddDevices(Findings& findings, const Value& node) {
  const std::string host(Text(node, "host"));
  for (const Value& device : Elements(node, "devices")) {
    const std::string name(Text(device, "name"));
    if (Text(device, "fit") == "sat_out") {
      findings.sat_out.push_back({.host = host, .name = name});
    }
    const std::uint64_t dropped = Count(device, "dropped_samples").value_or(0);
    findings.dropped += dropped;
    if (dropped > findings.most_dropped) {
      findings.most_dropped = dropped;
      findings.most = {.host = host, .name = name};
    }
  }
}

// The samples that the devices of the frame of `report` dropped, summed.
std::uint64_t DroppedIn(const Value& report) {
  std::uint64_t dropped = 0;
  for (const Value& node : Elements(report, "render_nodes")) {
    for (const Value& device : Elements(node, "devices")) {
      dropped += Count(device, "dropped_samples").value_or(0);
    }
  }
  return dropped;
}

// The mean luminance of the product `file` in `report`. None when the report
// has no such product, or no mean for it.
std::optional<double> MeanOf(const Value& report, std::string_view file) {
  for (const Value& product : Elements(report, "products")) {
    if (Text(product, "file") == file) {
      return Number(product, "mean_luminance");
    }
  }
  return std::nullopt;
}

// The jump of `product`, a product's entry, from the same product in the
// neighbors of `around`. None when it does not jump, or cannot be judged.
std::optional<Jump> JumpOf(const Value& product, const Surroundings& around) {
  if (around.before == nullptr || around.after == nullptr) {
    return std::nullopt;
  }
  const std::string file(Text(product, "file"));
  const std::optional<double> mean = Number(product, "mean_luminance");
  const std::optional<double> before = MeanOf(*around.before, file);
  const std::optional<double> after = MeanOf(*around.after, file);
  if (!mean.has_value() || !before.has_value() || !after.has_value() ||
      *mean <= 0.0 || *before <= 0.0 || *after <= 0.0) {
    return std::nullopt;
  }
  const double brighter = std::min(*mean / *before, *mean / *after);
  if (brighter >= kJumpFactor) {
    return Jump{
        .file = file,
        .direction = Direction::kBrighter,
        .factor = brighter,
    };
  }
  const double darker = std::min(*before / *mean, *after / *mean);
  if (darker >= kJumpFactor) {
    return Jump{
        .file = file,
        .direction = Direction::kDarker,
        .factor = darker,
    };
  }
  return std::nullopt;
}

// Adds to `findings` what the rules find in `product`, a product's entry,
// amid `around`.
void AddProduct(Findings& findings, const Value& product,
                const Surroundings& around) {
  if (std::optional<Jump> jump = JumpOf(product, around); jump.has_value()) {
    findings.jumps.push_back(*std::move(jump));
  }
  const std::optional<std::uint64_t> lit = Count(product, "lit_pixels");
  if (!lit.has_value()) {
    return;
  }
  ++findings.counted;
  if (*lit == 0) {
    findings.black.emplace_back(Text(product, "file"));
    return;
  }
  const std::uint64_t pixels = Count(product, "pixels").value_or(0);
  const double share =
      pixels == 0 ? 1.0
                  : static_cast<double>(*lit) / static_cast<double>(pixels);
  if (share < kAlmostBlackShare) {
    findings.almost_black.push_back(
        {.file = std::string(Text(product, "file")), .share = share});
  }
}

// The findings of the frame of `report`, amid `around`.
Findings FindingsIn(const Value& report, const Surroundings& around) {
  Findings findings;
  for (const Value& product : Elements(report, "products")) {
    AddProduct(findings, product, around);
  }
  for (const Value& node : Elements(report, "render_nodes")) {
    ++findings.render_nodes;
    AddDevices(findings, node);
  }
  if (findings.dropped > 0 &&
      (around.dropped_median == 0 ||
       findings.dropped >= kDroppedOverMedian * around.dropped_median)) {
    findings.dropped_named = Findings::Named::kYes;
  }
  return findings;
}

// How the text names `device`: its name alone in a frame of one render node,
// and its host and name otherwise.
std::string DeviceText(const Findings& findings, const Device& device) {
  return findings.render_nodes > 1
             ? std::format("{} {}", device.host, device.name)
             : device.name;
}

// The finding "black" of `findings`: "black", "black in beauty.exr", or
// empty when no product is black.
std::string BlackText(const Findings& findings) {
  if (findings.black.empty()) {
    return {};
  }
  if (findings.black.size() == findings.counted) {
    return "black";
  }
  std::string text = "black in ";
  for (std::size_t index = 0; index < findings.black.size(); ++index) {
    text += (index == 0 ? "" : ", ") + findings.black.at(index);
  }
  return text;
}

// `share` as a percentage with one decimal, cut rather than rounded, so that
// a share under the threshold never reads as 1.0%: "0.9%", or "under 0.1%".
std::string PercentText(double share) {
  const double tenths = std::floor(share * 1000.0);
  return tenths < 1.0 ? std::string("under 0.1%")
                      : std::format("{:.1f}%", tenths / 10.0);
}

// The finding "almost black" of `findings`: "almost black", "almost black in
// beauty.exr (0.3% of pixels lit)", or empty when no product is almost black.
std::string AlmostBlackText(const Findings& findings) {
  if (findings.almost_black.empty()) {
    return {};
  }
  if (findings.almost_black.size() == findings.counted) {
    return "almost black";
  }
  std::string text = "almost black in ";
  for (std::size_t index = 0; index < findings.almost_black.size(); ++index) {
    const AlmostBlack& product = findings.almost_black.at(index);
    text += std::format("{}{} ({} of pixels lit)", index == 0 ? "" : ", ",
                        product.file, PercentText(product.share));
  }
  return text;
}

// The word of `direction`, as the text and the JSON write it.
std::string_view DirectionWord(Direction direction) {
  return direction == Direction::kBrighter ? "brighter" : "darker";
}

// A device as an object of the JSON: its host and its name.
Object DeviceOf(const Device& device) {
  return Object{
      {.name = "host", .value = device.host},
      {.name = "device", .value = device.name},
  };
}

// The findings of `findings` about the products, as the JSON writes them.
Array ProductEntries(const Findings& findings) {
  Array entries;
  for (const std::string& file : findings.black) {
    entries.emplace_back(Object{
        {.name = "kind", .value = "black"},
        {.name = "product", .value = file},
    });
  }
  for (const AlmostBlack& product : findings.almost_black) {
    entries.emplace_back(Object{
        {.name = "kind", .value = "almost_black"},
        {.name = "product", .value = product.file},
        {.name = "lit_fraction", .value = product.share},
    });
  }
  for (const Jump& jump : findings.jumps) {
    entries.emplace_back(Object{
        {.name = "kind", .value = "brightness_jump"},
        {.name = "product", .value = jump.file},
        {
            .name = "direction",
            .value = std::string(DirectionWord(jump.direction)),
        },
        {.name = "factor", .value = jump.factor},
    });
  }
  return entries;
}

// Whether `first` and `second`, which follow one another, are one step of
// `run` apart, so that no frame is missing between them.
bool IsOneStepApart(const FrameFile& first, const FrameFile& second,
                    const RunFigures& run) {
  const std::optional<base::quantity::TimeCode> earlier =
      TimeCodeOf(first.report);
  const std::optional<base::quantity::TimeCode> later =
      TimeCodeOf(second.report);
  if (!earlier.has_value() || !later.has_value() || !run.step.has_value()) {
    return false;
  }
  return *later - *earlier <= *run.step * (1.0 + kStepTolerance);
}

// The line of the median of dropped samples, at depth 2, when it is above 0.
void AddDroppedMedian(Lines& lines, std::uint64_t median) {
  if (median > 0) {
    lines.Add(2, std::format("most frames drop samples: median {} per frame",
                             median));
  }
}

}  // namespace

RunFigures RunFiguresOf(std::span<const FrameFile> frames) {
  RunFigures run;
  std::vector<std::uint64_t> dropped;
  dropped.reserve(frames.size());
  for (const FrameFile& frame : frames) {
    dropped.push_back(DroppedIn(frame.report));
  }
  if (!dropped.empty()) {
    const auto middle = std::next(
        dropped.begin(), static_cast<std::ptrdiff_t>((dropped.size() - 1) / 2));
    std::ranges::nth_element(dropped, middle);
    run.dropped_median = *middle;
  }
  for (const auto& [first, second] : frames | std::views::pairwise) {
    const std::optional<base::quantity::TimeCode> earlier =
        TimeCodeOf(first.report);
    const std::optional<base::quantity::TimeCode> later =
        TimeCodeOf(second.report);
    if (earlier.has_value() && later.has_value() && *later > *earlier) {
      const base::quantity::TimeCodeInterval step = *later - *earlier;
      run.step = std::min(run.step.value_or(step), step);
    }
  }
  return run;
}

Surroundings SurroundingsOf(std::span<const FrameFile> frames,
                            std::size_t index, const RunFigures& run) {
  UMBRA_EXPECTS(index < frames.size(), "the frame is one of the frames");
  Surroundings around{.dropped_median = run.dropped_median};
  const std::span<const FrameFile> from = frames.subspan(index);
  if (index > 0) {
    const FrameFile& before = frames.subspan(index - 1).front();
    if (IsOneStepApart(before, from.front(), run)) {
      around.before = &before.report;
    }
  }
  if (from.size() > 1) {
    const FrameFile& after = from.subspan(1).front();
    if (IsOneStepApart(from.front(), after, run)) {
      around.after = &after.report;
    }
  }
  return around;
}

std::string FindingsText(const Value& report, const Surroundings& around) {
  const Findings findings = FindingsIn(report, around);
  std::vector<std::string> parts;
  for (std::string text : {BlackText(findings), AlmostBlackText(findings)}) {
    if (!text.empty()) {
      parts.push_back(std::move(text));
    }
  }
  for (const Jump& jump : findings.jumps) {
    parts.push_back(std::format("{:.1f}× {} than its neighbors in {}",
                                jump.factor, DirectionWord(jump.direction),
                                jump.file));
  }
  for (const Device& device : findings.sat_out) {
    parts.push_back(std::format("{} sat out", DeviceText(findings, device)));
  }
  if (findings.dropped_named == Findings::Named::kYes) {
    parts.push_back(std::format("{} dropped as NaN or infinite (most on {})",
                                Counted(findings.dropped, "sample", "samples"),
                                DeviceText(findings, findings.most)));
  }
  std::string text;
  for (const std::string& part : parts) {
    text += (text.empty() ? "" : "; ") + part;
  }
  return text;
}

Array FindingsOf(const Value& report, const Surroundings& around) {
  const Findings findings = FindingsIn(report, around);
  Array entries = ProductEntries(findings);
  for (const Device& device : findings.sat_out) {
    Object entry{{.name = "kind", .value = "sat_out"}};
    std::ranges::move(DeviceOf(device), std::back_inserter(entry));
    entries.emplace_back(std::move(entry));
  }
  if (findings.dropped_named == Findings::Named::kYes) {
    Object most = DeviceOf(findings.most);
    most.push_back({.name = "samples", .value = findings.most_dropped});
    entries.emplace_back(Object{
        {.name = "kind", .value = "dropped_samples"},
        {.name = "samples", .value = findings.dropped},
        {.name = "most", .value = std::move(most)},
    });
  }
  return entries;
}

Value WithFindings(const Value& report, const Surroundings& around) {
  const auto* const members = std::get_if<Object>(&report.data());
  if (members == nullptr) {
    return report;
  }
  Object joined = *members;
  joined.push_back({.name = "findings", .value = FindingsOf(report, around)});
  return joined;
}

void AddFramesToLookAt(Lines& lines, std::span<const FrameFile> frames) {
  const RunFigures run = RunFiguresOf(frames);
  std::vector<std::pair<std::string, std::string>> named;
  for (const auto& [index, frame] : std::views::enumerate(frames)) {
    std::string text = FindingsText(
        frame.report,
        SurroundingsOf(frames, static_cast<std::size_t>(index), run));
    if (!text.empty()) {
      named.emplace_back(FrameName(frame.report), std::move(text));
    }
  }
  if (named.empty()) {
    lines.Add(1, "frames to look at", "none");
    AddDroppedMedian(lines, run.dropped_median);
    return;
  }
  lines.Add(1, "frames to look at",
            std::format("{} of {}", named.size(), frames.size()));
  AddDroppedMedian(lines, run.dropped_median);
  const std::size_t shown = std::min(named.size(), kFramesNamed);
  std::size_t width = 0;
  for (const auto& [name, text] : std::span(named).first(shown)) {
    width = std::max(width, name.size());
  }
  for (const auto& [name, text] : std::span(named).first(shown)) {
    lines.Add(2, std::format("frame {:<{}}   {}", name, width, text));
  }
  if (named.size() > shown) {
    const std::size_t rest = named.size() - shown;
    lines.Add(
        2, std::format("and {} more {}", rest, rest == 1 ? "frame" : "frames"));
  }
}

}  // namespace umbra::stats
