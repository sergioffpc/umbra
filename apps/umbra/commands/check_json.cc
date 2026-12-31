// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra check` prints its figures (apps/umbra/commands/check_json.h).
// A tree's nodes come before their children, so the nodes are turned into
// JSON from the last to the first: each node finds its children's values
// made.

#include "commands/check_json.h"

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "commands/command.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/build.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/device/pipeline/memory_check.h"
#include "umbra/device/pipeline/memory_tree.h"
#include "umbra/shared/metric/byte_range.h"
#include "umbra/shared/metric/commit_figures.h"
#include "umbra/shared/metric/device_kind.h"
#include "umbra/shared/metric/hints.h"

namespace umbra::commands {
namespace {

namespace json = ::umbra::base::bridge::json;
using ::umbra::device::pipeline::DeviceGroup;
using ::umbra::device::pipeline::MemoryNode;
using ::umbra::device::pipeline::MemoryTree;
using ::umbra::device::pipeline::NodeKind;
using ::umbra::device::pipeline::Verdict;

// The name of `kind` in the JSON.
std::string_view KindName(NodeKind kind) {
  switch (kind) {
    case NodeKind::kStage:
      return "stage";
    case NodeKind::kPlaced:
      return "placed";
    case NodeKind::kNotOfAPrim:
      return "not_of_a_prim";
    case NodeKind::kRest:
      return "rest";
  }
  return "stage";
}

// The name of `verdict` in the JSON.
std::string_view VerdictName(Verdict verdict) {
  switch (verdict) {
    case Verdict::kFits:
      return "fits";
    case Verdict::kDoesNotFit:
      return "does_not_fit";
    case Verdict::kCannotTell:
      return "cannot_tell";
    case Verdict::kNoCapacity:
      return "no_capacity";
  }
  return "no_capacity";
}

// The bytes of each kind of `node` that holds any, as [minimum, maximum].
json::Object KindsOf(const MemoryNode& node) {
  json::Object kinds;
  for (std::size_t kind = 0; kind < shared::metric::kMemoryKinds; ++kind) {
    const shared::metric::ByteRange& range = node.bytes.ranges.at(kind);
    if (range.maximum.Value() > 0) {
      kinds.push_back({
          .name = std::string(shared::metric::kMemoryKindNames.at(kind)),
          .value = json::Array{range.minimum, range.maximum},
      });
    }
  }
  return kinds;
}

// The members of `node`, besides its children.
json::Object NodeOf(const MemoryNode& node) {
  const shared::metric::ByteRange total = node.bytes.total();
  return {
      {.name = "name", .value = device::pipeline::NameOf(node)},
      {.name = "kind", .value = KindName(node.kind)},
      {.name = "minimum_bytes", .value = total.minimum},
      {.name = "maximum_bytes", .value = total.maximum},
      {.name = "kinds", .value = KindsOf(node)},
      {.name = "users", .value = node.users},
      {.name = "instances", .value = node.instances},
      {
          .name = "triangles",
          .value = node.triangles.has_value() ? json::Value(*node.triangles)
                                              : json::Value(nullptr),
      },
      {.name = "folded", .value = node.folded},
      {.name = "frame", .value = node.frame.Position()},
  };
}

// `tree`'s root as JSON, with every node under it.
json::Value TreeOf(const MemoryTree& tree) {
  std::vector<json::Value> made(tree.nodes.size());
  for (const std::size_t index :
       std::views::iota(0UZ, tree.nodes.size()) | std::views::reverse) {
    const MemoryNode& node = tree.nodes.at(index);
    json::Array children;
    for (const device::pipeline::NodeIndex child : node.children) {
      children.push_back(std::move(made.at(child.Position())));
    }
    json::Object members = NodeOf(node);
    members.push_back({.name = "children", .value = std::move(children)});
    made.at(index) = std::move(members);
  }
  return made.empty() ? json::Value(nullptr) : std::move(made.front());
}

// `group` as JSON.
json::Value GroupOf(const DeviceGroup& group) {
  json::Array devices;
  for (const std::string& device : group.devices) {
    devices.emplace_back(device);
  }
  const MemoryTree cut = device::pipeline::CutForDisplay(group.tree);
  json::Object not_of_a_prim = NodeOf(cut.not_of_a_prim);
  not_of_a_prim.push_back({.name = "children", .value = json::Array{}});
  const std::optional<shared::metric::MemoryKind> deciding =
      group.judgment.deciding;
  return json::Object{
      {.name = "devices", .value = std::move(devices)},
      {.name = "kind", .value = shared::metric::DeviceKindName(group.kind)},
      {
          .name = "capacity_bytes",
          .value = group.capacity.has_value() ? json::Value(*group.capacity)
                                              : json::Value(nullptr),
      },
      {.name = "verdict", .value = VerdictName(group.judgment.verdict)},
      {.name = "frame", .value = group.frame.Position()},
      {.name = "minimum_bytes", .value = group.judgment.bytes.minimum},
      {.name = "maximum_bytes", .value = group.judgment.bytes.maximum},
      {.name = "too_many_bytes", .value = group.judgment.too_much},
      {
          .name = "deciding_kind",
          .value = deciding.has_value()
                       ? json::Value(shared::metric::kMemoryKindNames.at(
                             static_cast<std::size_t>(*deciding)))
                       : json::Value(nullptr),
      },
      {.name = "tree", .value = TreeOf(cut)},
      {.name = "not_of_a_prim", .value = std::move(not_of_a_prim)},
  };
}

// `hint` as JSON.
json::Value HintOf(const shared::metric::Hint& hint) {
  json::Object figures;
  for (const shared::metric::HintFigure& figure : hint.figures) {
    figures.push_back({.name = figure.name, .value = figure.value});
  }
  return json::Object{
      {.name = "rule", .value = hint.rule},
      {.name = "devices", .value = hint.device},
      {.name = "finding", .value = hint.finding},
      {.name = "remedy", .value = hint.remedy},
      {.name = "figures", .value = std::move(figures)},
  };
}

// The line of JSON of `report`.
json::Value LineOf(const CheckReport& report) {
  base::core::Build build = base::core::ThisBuild();
  json::Array times;
  for (const std::optional<base::quantity::TimeCode>& time : report.times) {
    times.push_back(time.has_value() ? json::Value(time->Value())
                                     : json::Value(nullptr));
  }
  json::Array groups;
  for (const DeviceGroup& group : report.groups) {
    groups.push_back(GroupOf(group));
  }
  json::Array hints;
  for (const shared::metric::Hint& hint : report.hints) {
    hints.push_back(HintOf(hint));
  }
  return json::Object{
      {.name = "schema", .value = 1},
      {.name = "version", .value = std::move(build.version)},
      {.name = "commit", .value = std::move(build.commit)},
      {
          .name = "scene",
          .value = std::filesystem::path(report.scene).stem().string(),
      },
      {.name = "settings", .value = report.settings},
      {.name = "frames", .value = std::move(times)},
      {
          .name = "fits",
          .value = device::pipeline::HasFittingGroup(report.groups),
      },
      {.name = "groups", .value = std::move(groups)},
      {.name = "hints", .value = std::move(hints)},
  };
}

}  // namespace

int PrintCheck(const CheckReport& report, CheckOutput output) {
  if (output == CheckOutput::kJson) {
    return PrintDryRunLine(LineOf(report));
  }
  std::string text = device::pipeline::CheckText(report.groups, report.names);
  if (!report.hints.empty()) {
    text += '\n';
  }
  for (const shared::metric::Hint& hint : report.hints) {
    text += shared::metric::HintLine(hint) + "\n";
  }
  std::print(stdout, "{}", text);
  return kExitSuccess;
}

}  // namespace umbra::commands
