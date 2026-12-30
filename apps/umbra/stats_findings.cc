// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the findings of a frame are drawn from its report. What they are is in
// apps/umbra/stats_findings.h.
//
// 1. Read the report once into Findings: the products whose `lit_pixels` is 0,
//    the devices whose `fit` is `sat_out`, and the samples each device dropped.
// 2. Write them as a line of text, or as the array of the JSON.
//
// A member that is missing or null counts as no finding, so a report with no
// `lit_pixels`, or with a render node that was lost, reads without an error.

#include "stats_findings.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "stats_fields.h"
#include "stats_files.h"
#include "umbra/base/bridge/json/json.h"

namespace umbra::stats {
namespace {

using ::umbra::base::bridge::json::Array;
using ::umbra::base::bridge::json::Object;
using ::umbra::base::bridge::json::Value;

// A device of a frame: the host of its render node, and its name.
struct Device {
  std::string host;
  std::string name;
};

// What the rules find in the report of one frame.
struct Findings {
  // The products of the frame that have a count of lit pixels.
  std::size_t counted = 0;
  // The render nodes of the frame.
  std::size_t render_nodes = 0;
  // The files of the products whose color is black.
  std::vector<std::string> black;
  // The devices that sat the frame out.
  std::vector<Device> sat_out;
  // The samples dropped, every device's summed.
  std::uint64_t dropped = 0;
  // The device that dropped the most.
  Device most;
  // The samples that `most` dropped.
  std::uint64_t most_dropped = 0;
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

// The findings of the frame of `report`.
Findings FindingsIn(const Value& report) {
  Findings findings;
  for (const Value& product : Elements(report, "products")) {
    const auto lit = Count(product, "lit_pixels");
    if (!lit.has_value()) {
      continue;
    }
    ++findings.counted;
    if (*lit == 0) {
      findings.black.emplace_back(Text(product, "file"));
    }
  }
  for (const Value& node : Elements(report, "render_nodes")) {
    ++findings.render_nodes;
    AddDevices(findings, node);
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

// A device as an object of the JSON: its host and its name.
Object DeviceOf(const Device& device) {
  return Object{
      {.name = "host", .value = device.host},
      {.name = "device", .value = device.name},
  };
}

}  // namespace

std::string FindingsText(const Value& report) {
  const Findings findings = FindingsIn(report);
  std::vector<std::string> parts;
  if (std::string black = BlackText(findings); !black.empty()) {
    parts.push_back(std::move(black));
  }
  for (const Device& device : findings.sat_out) {
    parts.push_back(std::format("{} sat out", DeviceText(findings, device)));
  }
  if (findings.dropped > 0) {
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

Array FindingsOf(const Value& report) {
  const Findings findings = FindingsIn(report);
  Array entries;
  for (const std::string& file : findings.black) {
    entries.emplace_back(Object{
        {.name = "kind", .value = "black"},
        {.name = "product", .value = file},
    });
  }
  for (const Device& device : findings.sat_out) {
    Object entry{{.name = "kind", .value = "sat_out"}};
    std::ranges::move(DeviceOf(device), std::back_inserter(entry));
    entries.emplace_back(std::move(entry));
  }
  if (findings.dropped > 0) {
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

Value WithFindings(const Value& report) {
  const auto* const members = std::get_if<Object>(&report.data());
  if (members == nullptr) {
    return report;
  }
  Object joined = *members;
  joined.push_back({.name = "findings", .value = FindingsOf(report)});
  return joined;
}

void AddFramesToLookAt(Lines& lines, std::span<const FrameFile> frames) {
  std::vector<std::pair<std::string, std::string>> named;
  for (const FrameFile& frame : frames) {
    if (std::string text = FindingsText(frame.report); !text.empty()) {
      named.emplace_back(FrameName(frame.report), std::move(text));
    }
  }
  if (named.empty()) {
    lines.Add(1, "frames to look at", "none");
    return;
  }
  lines.Add(1, "frames to look at",
            std::format("{} of {}", named.size(), frames.size()));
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
