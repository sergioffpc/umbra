// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a check judges each device and lays out its text
// (include/umbra/device/pipeline/memory_check.h).
//
// - Judge compares the whole range with the capacity. Of a range that holds
//   the capacity, the kind of the widest range decides, since its two ends
//   are furthest apart.
// - MergeFrames walks each later frame's tree from its root, as each node
//   comes before its children. It finds each node in the merged tree by its
//   parent there, its kind and its path, and keeps the fields of the larger
//   maximum. New nodes join their parent. The children are ordered again at
//   the end.
// - GroupDevices merges each device's frames, and judges each frame. A
//   device's worst frame is the most severe verdict, then the largest
//   maximum. Devices join the first group of their kind, capacity and bytes.
// - CheckText writes a group's line, then the rows of its cut tree, depth
//   first. A row is the node's bytes, aligned right, the lines that join it
//   to its parent, its name, and its note. The rows' columns are counted in
//   characters, not in bytes, since the lines and the dash of a range take
//   more than one byte each in UTF-8.

#include "umbra/device/pipeline/memory_check.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/device/pipeline/memory_tree.h"
#include "umbra/shared/metric/byte_range.h"
#include "umbra/shared/metric/commit_figures.h"

namespace umbra::device::pipeline {
namespace {

using ::umbra::base::quantity::Bytes;
using ::umbra::base::quantity::FrameIndex;
using ::umbra::shared::metric::ByteRange;
using ::umbra::shared::metric::kMemoryKindNames;
using ::umbra::shared::metric::kMemoryKinds;
using ::umbra::shared::metric::MemoryKind;
using ::umbra::shared::metric::RangeByKind;

// The most kinds the note of the node of no prim names.
constexpr std::size_t kNamedKinds = 3;
// The spaces before each row of a tree.
constexpr std::size_t kIndent = 2;
// The line that joins a node to its parent, and that of a parent's last
// child.
constexpr std::string_view kJoint = "├── ";
constexpr std::string_view kLastJoint = "└── ";

// The kind of the widest range of `bytes`. Of two alike, the first.
MemoryKind WidestKind(const RangeByKind& bytes) {
  std::size_t widest = 0;
  Bytes width;
  for (std::size_t kind = 0; kind < kMemoryKinds; ++kind) {
    const ByteRange& range = bytes.ranges.at(kind);
    if (range.maximum - range.minimum > width) {
      width = range.maximum - range.minimum;
      widest = kind;
    }
  }
  return static_cast<MemoryKind>(widest);
}

// How severe `verdict` is, for the choice of a device's worst frame: the
// larger, the worse.
int SeverityOf(Verdict verdict) {
  switch (verdict) {
    case Verdict::kFits:
      return 0;
    case Verdict::kNoCapacity:
      return 1;
    case Verdict::kCannotTell:
      return 2;
    case Verdict::kDoesNotFit:
      return 3;
  }
  return 0;
}

// Whether `judgment` is worse than `other`.
bool IsWorse(const Judgment& judgment, const Judgment& other) {
  const int severity = SeverityOf(judgment.verdict);
  const int other_severity = SeverityOf(other.verdict);
  if (severity != other_severity) {
    return severity > other_severity;
  }
  return judgment.bytes.maximum > other.bytes.maximum;
}

// The key of a node among the merged nodes: its parent's position, its kind
// and its path.
std::string KeyOf(std::size_t parent, const MemoryNode& node) {
  return std::format("{}\x1f{}\x1f{}", parent, static_cast<int>(node.kind),
                     node.path);
}

// Gives `into` the fields of `node`, of the frame `frame`, but not its
// children.
void TakeFields(const MemoryNode& node, FrameIndex frame, MemoryNode& into) {
  std::vector<NodeIndex> children = std::move(into.children);
  into = node;
  into.children = std::move(children);
  into.frame = frame;
}

// Keeps the fields of `node`, of `frame`, in `into` when its maximum is the
// larger.
void KeepLarger(const MemoryNode& node, FrameIndex frame, MemoryNode& into) {
  if (node.bytes.total().maximum > into.bytes.total().maximum) {
    TakeFields(node, frame, into);
  }
}

// The positions of merged nodes by their keys (KeyOf).
using NodeKeys = std::unordered_map<std::string, std::size_t>;

// Merges `node`, a child of `parent` in `merged`, of the frame `frame`, into
// `merged`, whose nodes `keys` finds. Returns its position in `merged`.
std::size_t MergeNode(const MemoryNode& node, std::size_t parent,
                      FrameIndex frame, MemoryTree& merged, NodeKeys& keys) {
  std::string key = KeyOf(parent, node);
  if (const auto found = keys.find(key); found != keys.end()) {
    KeepLarger(node, frame, merged.nodes.at(found->second));
    return found->second;
  }
  const std::size_t position = merged.nodes.size();
  merged.nodes.emplace_back();
  TakeFields(node, frame, merged.nodes.back());
  merged.nodes.at(parent).children.emplace_back(
      static_cast<NodeIndex::Rep>(position));
  keys.emplace(std::move(key), position);
  return position;
}

// Merges `tree`, the tree of `frame`, into `merged`, whose nodes `keys`
// finds.
void MergeInto(const MemoryTree& tree, FrameIndex frame, MemoryTree& merged,
               NodeKeys& keys) {
  // The position in `merged` of each node of `tree`.
  std::vector<std::size_t> placed(tree.nodes.size(), 0);
  KeepLarger(tree.root(), frame, merged.nodes.front());
  for (std::size_t parent = 0; parent < tree.nodes.size(); ++parent) {
    for (const NodeIndex child : tree.nodes.at(parent).children) {
      placed.at(child.Position()) =
          MergeNode(tree.at(child), placed.at(parent), frame, merged, keys);
    }
  }
  KeepLarger(tree.not_of_a_prim, frame, merged.not_of_a_prim);
}

// The trees of `device`, merged, and its worst frame with its verdict.
DeviceGroup GroupOf(const CheckedDevice& device) {
  DeviceGroup group{
      .devices = {device.name},
      .kind = device.kind,
      .capacity = device.capacity,
      .judgment = {},
      .frame = FrameIndex(0),
      .tree = MergeFrames(device.frames),
  };
  for (std::size_t frame = 0; frame < device.frames.size(); ++frame) {
    const Judgment judgment =
        Judge(device.frames.at(frame).ByKind(), device.capacity);
    if (frame == 0 || IsWorse(judgment, group.judgment)) {
      group.judgment = judgment;
      group.frame = FrameIndex(static_cast<FrameIndex::Rep>(frame));
    }
  }
  return group;
}

// Whether `device`'s group is `group`.
bool IsOfGroup(const DeviceGroup& device, const DeviceGroup& group) {
  return device.kind == group.kind && device.capacity == group.capacity &&
         device.tree.ByKind() == group.tree.ByKind() &&
         device.judgment.bytes == group.judgment.bytes;
}

// The name of `frame` among `frames`, or empty when it has none.
std::string_view NameAt(std::span<const std::string> frames, FrameIndex frame) {
  return frame.Position() < frames.size()
             ? std::string_view(frames.subspan(frame.Position(), 1).front())
             : std::string_view();
}

// The characters of `text`, in UTF-8: its bytes that begin a character.
std::size_t ColumnsOf(std::string_view text) {
  return static_cast<std::size_t>(std::ranges::count_if(text, [](char byte) {
    return (static_cast<unsigned char>(byte) & 0xC0U) != 0x80U;
  }));
}

// `text`, then spaces to `columns` characters.
std::string PaddedRight(std::string text, std::size_t columns) {
  const std::size_t used = ColumnsOf(text);
  text.append(columns > used ? columns - used : 0, ' ');
  return text;
}

// The line of `group` (see the top of memory_check.h). `when` is " in
// <frame>" for a check of several frames, and empty otherwise.
std::string LineOf(const DeviceGroup& group, std::string_view when) {
  const std::string names = DeviceNames(group.devices);
  const Judgment& judgment = group.judgment;
  const std::string bytes = RangeText(judgment.bytes);
  if (!group.capacity.has_value() || judgment.verdict == Verdict::kNoCapacity) {
    return std::format("{}: its memory is unknown{}. {}.", names, when, bytes);
  }
  const std::string capacity = std::format(
      "of {}{}", *group.capacity, group.devices.size() > 1 ? " each" : "");
  switch (judgment.verdict) {
    case Verdict::kFits:
      return std::format("{}: it fits{}. {}, {}.", names, when, bytes,
                         capacity);
    case Verdict::kDoesNotFit:
      return std::format("{}: it does not fit{}. {}, {}: {} too much.", names,
                         when, bytes, capacity, judgment.too_much);
    case Verdict::kCannotTell:
    case Verdict::kNoCapacity:
      break;
  }
  const MemoryKind kind = judgment.deciding.value_or(MemoryKind::kStructures);
  return std::format("{}: it cannot tell{}. {}, {}: {} take {}, and decide it.",
                     names, when, bytes, capacity,
                     kMemoryKindNames.at(static_cast<std::size_t>(kind)),
                     RangeText(group.tree.ByKind().at(kind)));
}

// The largest kinds of `bytes`, at most kNamedKinds, as "films 2 GiB,
// paths 1 GiB". The kinds of no bytes are left out.
std::string KindsText(const RangeByKind& bytes) {
  std::vector<std::size_t> kinds(kMemoryKinds);
  for (std::size_t kind = 0; kind < kMemoryKinds; ++kind) {
    kinds.at(kind) = kind;
  }
  std::ranges::stable_sort(
      kinds, [&bytes](std::size_t left, std::size_t right) {
        return bytes.ranges.at(left).maximum > bytes.ranges.at(right).maximum;
      });
  std::string text;
  for (std::size_t named = 0; named < kNamedKinds; ++named) {
    const std::size_t kind = kinds.at(named);
    if (bytes.ranges.at(kind).maximum == Bytes()) {
      break;
    }
    text += std::format("{}{} {}", text.empty() ? "" : ", ",
                        kMemoryKindNames.at(kind),
                        RangeText(bytes.ranges.at(kind)));
  }
  return text;
}

// The note of `node`: what it is shared by, its triangles, the nodes it
// folds and, from `frames` when there are several, its frame. The kinds of
// the node of no prim.
std::string NoteOfRow(const MemoryNode& node,
                      std::span<const std::string> frames) {
  if (node.kind == NodeKind::kNotOfAPrim) {
    return KindsText(node.bytes);
  }
  std::vector<std::string> parts;
  if (std::string shared = NoteOf(node); !shared.empty()) {
    parts.push_back(std::move(shared));
  }
  if (node.triangles.has_value()) {
    parts.push_back(std::format("{} triangles", *node.triangles));
  }
  if (node.kind == NodeKind::kRest) {
    parts.push_back(node.folded == NodeCount(1)
                        ? std::string("1 node")
                        : std::format("{} nodes", node.folded));
  } else if (frames.size() > 1 && node.frame.Position() < frames.size()) {
    parts.push_back(std::format("in {}", NameAt(frames, node.frame)));
  }
  std::string note;
  for (const std::string& part : parts) {
    note += note.empty() ? part : "; " + part;
  }
  return note;
}

// One row of a tree, in columns.
struct Row {
  // The node's bytes, as text.
  std::string amount;
  // The lines that join it to its parent, and its name.
  std::string name;
  // Its note, or empty.
  std::string note;
};

// How a row joins its parent.
enum class Joint : std::uint8_t {
  // It is at the top, and joins none.
  kTop,
  // It is a child before its parent's last.
  kMiddle,
  // It is its parent's last child.
  kLast,
};

// The line of `joint` before a row's name.
std::string_view JointText(Joint joint) {
  switch (joint) {
    case Joint::kTop:
      return "";
    case Joint::kMiddle:
      return kJoint;
    case Joint::kLast:
      return kLastJoint;
  }
  return "";
}

// The line that a row of `joint` draws before the rows of its children.
std::string_view UnderText(Joint joint) {
  switch (joint) {
    case Joint::kTop:
      return "";
    case Joint::kMiddle:
      return "│   ";
    case Joint::kLast:
      return "    ";
  }
  return "";
}

// A node whose row is still to write, with the lines before it.
struct PendingRow {
  // The node.
  const MemoryNode* node;
  // What the lines of its ancestors put before it.
  std::string prefix;
  // How it joins its parent.
  Joint joint = Joint::kTop;
  // The parent's name, or empty for a node at the top.
  std::string parent;
};

// The longest whole path that a row shows, in characters. A longer one, such
// as the path that Hydra gives a native instance's prototype, shows its last
// name alone.
constexpr std::size_t kLongestPath = 48;

// The name of `node` in its row, under a parent named `parent`, or at the
// top when `parent` is empty:
// - "the rest" for the rest of the parent;
// - the rest of its path when the path lies under the parent's, "Facade"
//   under "/World";
// - "…/" and its last name for a path longer than kLongestPath;
// - the whole name otherwise.
std::string RowName(const MemoryNode& node, std::string_view parent) {
  std::string name = NameOf(node);
  if (node.kind == NodeKind::kRest) {
    return parent.empty() ? name : std::string("the rest");
  }
  if (!parent.empty() && name.size() > parent.size() + 1 &&
      name.starts_with(parent) && name.at(parent.size()) == '/') {
    return name.substr(parent.size() + 1);
  }
  const std::size_t last = name.rfind('/');
  if (ColumnsOf(name) > kLongestPath && last != std::string::npos &&
      last + 1 < name.size()) {
    return "…/" + name.substr(last + 1);
  }
  return name;
}

// The rows of `top`, of `tree`, and of the nodes under it, depth first. A
// stack holds the nodes still to write, the next one on top.
std::vector<Row> RowsUnder(const MemoryTree& tree, const MemoryNode& top,
                           std::span<const std::string> frames) {
  std::vector<Row> rows;
  std::vector<PendingRow> pending = {
      {.node = &top, .prefix = {}, .joint = Joint::kTop, .parent = {}},
  };
  while (!pending.empty()) {
    const PendingRow next = std::move(pending.back());
    pending.pop_back();
    const MemoryNode& node = *next.node;
    rows.push_back({
        .amount = RangeText(node.bytes.total()),
        .name = next.prefix + std::string(JointText(next.joint)) +
                RowName(node, next.parent),
        .note = NoteOfRow(node, frames),
    });
    const std::string under = next.prefix + std::string(UnderText(next.joint));
    const std::string name = NameOf(node);
    for (const std::size_t child :
         std::views::iota(0UZ, node.children.size()) | std::views::reverse) {
      pending.push_back({
          .node = &tree.at(node.children.at(child)),
          .prefix = under,
          .joint =
              child + 1 == node.children.size() ? Joint::kLast : Joint::kMiddle,
          .parent = name,
      });
    }
  }
  return rows;
}

// The rows of `tree` cut for a person: the root's children, then the node of
// no prim when it holds any byte.
std::vector<Row> RowsOf(const MemoryTree& tree,
                        std::span<const std::string> frames) {
  const MemoryTree cut = CutForDisplay(tree);
  std::vector<Row> rows;
  for (const NodeIndex child : cut.root().children) {
    std::ranges::move(RowsUnder(cut, cut.at(child), frames),
                      std::back_inserter(rows));
  }
  if (cut.not_of_a_prim.bytes.total().maximum > Bytes()) {
    std::ranges::move(RowsUnder(cut, cut.not_of_a_prim, frames),
                      std::back_inserter(rows));
  }
  return rows;
}

// The text of `rows`, each indented, with its columns aligned.
std::string TextOf(std::span<const Row> rows) {
  std::size_t bytes = 0;
  std::size_t names = 0;
  for (const Row& row : rows) {
    bytes = std::max(bytes, ColumnsOf(row.amount));
    names = std::max(names, ColumnsOf(row.name));
  }
  std::string text;
  for (const Row& row : rows) {
    const std::size_t used = ColumnsOf(row.amount);
    text += std::string(kIndent + bytes - used, ' ') + row.amount + "  ";
    text += row.note.empty() ? row.name
                             : PaddedRight(row.name, names) + "  " + row.note;
    text += '\n';
  }
  return text;
}

}  // namespace

Judgment Judge(const RangeByKind& bytes, std::optional<Bytes> capacity) {
  Judgment judgment{
      .verdict = Verdict::kNoCapacity,
      .bytes = bytes.total(),
      .too_much = Bytes(),
      .deciding = std::nullopt,
  };
  if (!capacity.has_value()) {
    judgment.verdict = Verdict::kNoCapacity;
  } else if (judgment.bytes.maximum <= *capacity) {
    judgment.verdict = Verdict::kFits;
  } else if (judgment.bytes.minimum > *capacity) {
    judgment.verdict = Verdict::kDoesNotFit;
    judgment.too_much = judgment.bytes.minimum - *capacity;
  } else {
    judgment.verdict = Verdict::kCannotTell;
    judgment.deciding = WidestKind(bytes);
  }
  return judgment;
}

MemoryTree MergeFrames(std::span<const MemoryTree> frames) {
  if (frames.empty()) {
    MemoryTree empty;
    empty.nodes.emplace_back().path = "/";
    return empty;
  }
  MemoryTree merged = frames.front();
  NodeKeys keys;
  for (std::size_t parent = 0; parent < merged.nodes.size(); ++parent) {
    for (const NodeIndex child : merged.nodes.at(parent).children) {
      keys.emplace(KeyOf(parent, merged.at(child)), child.Position());
    }
  }
  for (std::size_t frame = 1; frame < frames.size(); ++frame) {
    MergeInto(frames.subspan(frame, 1).front(),
              FrameIndex(static_cast<FrameIndex::Rep>(frame)), merged, keys);
  }
  for (MemoryNode& node : merged.nodes) {
    std::ranges::stable_sort(node.children,
                             [&merged](NodeIndex left, NodeIndex right) {
                               return merged.at(left).bytes.total().maximum >
                                      merged.at(right).bytes.total().maximum;
                             });
  }
  return merged;
}

std::vector<DeviceGroup> GroupDevices(std::span<const CheckedDevice> devices) {
  std::vector<DeviceGroup> groups;
  for (const CheckedDevice& device : devices) {
    DeviceGroup grouped = GroupOf(device);
    const auto found =
        std::ranges::find_if(groups, [&grouped](const DeviceGroup& group) {
          return IsOfGroup(grouped, group);
        });
    if (found != groups.end()) {
      found->devices.push_back(device.name);
    } else {
      groups.push_back(std::move(grouped));
    }
  }
  return groups;
}

bool HasFittingGroup(std::span<const DeviceGroup> groups) {
  return std::ranges::any_of(groups, [](const DeviceGroup& group) {
    return group.judgment.verdict == Verdict::kFits;
  });
}

std::string RangeText(const ByteRange& range) {
  std::string maximum = std::format("{}", range.maximum);
  std::string minimum = std::format("{}", range.minimum);
  if (range.IsExact() || minimum == maximum) {
    return maximum;
  }
  const std::size_t space = minimum.rfind(' ');
  if (space != std::string::npos &&
      maximum.ends_with(std::string_view(minimum).substr(space))) {
    minimum.resize(space);
  }
  return std::format("{} – {}", minimum, maximum);
}

std::string DeviceNames(std::span<const std::string> devices) {
  std::string names;
  for (const std::string& device : devices) {
    names += names.empty() ? device : ", " + device;
  }
  return names;
}

std::string CheckText(std::span<const DeviceGroup> groups,
                      std::span<const std::string> frames) {
  std::string text;
  for (const DeviceGroup& group : groups) {
    const std::string frame =
        frames.size() > 1 && group.frame.Position() < frames.size()
            ? std::format(" in {}", NameAt(frames, group.frame))
            : std::string();
    text += (text.empty() ? "" : "\n") + LineOf(group, frame) + "\n";
    if (group.judgment.verdict != Verdict::kFits) {
      text += "\n" + TextOf(RowsOf(group.tree, frames));
    }
  }
  return text;
}

}  // namespace umbra::device::pipeline
