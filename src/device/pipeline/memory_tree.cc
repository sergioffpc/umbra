// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a memory estimate becomes a tree of the stage's prims, and how a view
// cuts the tree (include/umbra/device/pipeline/memory_tree.h).
//
// 1. Each prim of the estimate gets its place, a path of the stage: the
//    meshes, the lights and the cameras first, then the materials, from the
//    places of the prototypes that bind them, then the textures, from those of
//    the materials and the lights that read them.
// 2. Each place gets a node, and so does each of its ancestors, up to the
//    root. A prim placed at its own path is that node. A prim placed at
//    another path is a child of that path's node. A node is always made after
//    its parent, so it comes after it among the nodes.
// 3. From the last node to the first, each node adds its bytes to its
//    parent's. Every node has then the bytes of its subtree. Each node then
//    orders its children by their maximum, the largest first.
//
// The nearest common ancestor of two paths is their longest common run of
// whole names:
//
//   /World/A/x   and   /World/A/y    →   /World/A
//   /World/AB    and   /World/AC     →   /World
//   /World/A     and   /World/A/y    →   /World/A
//   /A/x         and   /B/y          →   /
//
// The view of a tree is made from the root down, a node at a time: each shown
// node's children are shown or folded, and the shown ones are visited next.
// Neither walk recurses, so a deep stage needs no deep stack.

#include "umbra/device/pipeline/memory_tree.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/frame_counts.h"
#include "umbra/contract/prim/instance.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/device/pipeline/memory_estimate.h"

namespace umbra::device::pipeline {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The path of the stage's root.
constexpr std::string_view kRoot = "/";

// Whether `path` is an absolute path of the stage, as a prim's is.
bool IsStagePath(std::string_view path) { return path.starts_with('/'); }

// Whether `path` is `ancestor`, or lies under it.
bool IsWithin(std::string_view path, std::string_view ancestor) {
  return path.starts_with(ancestor) &&
         (path.size() == ancestor.size() || ancestor == kRoot ||
          path.at(ancestor.size()) == '/');
}

// The nearest common ancestor of two absolute paths (see the top of this
// file).
std::string_view CommonAncestor(std::string_view first,
                                std::string_view second) {
  if (IsWithin(second, first)) {
    return first;
  }
  if (IsWithin(first, second)) {
    return second;
  }
  const auto [mismatch, ignored] = std::ranges::mismatch(first, second);
  const auto common = static_cast<std::size_t>(mismatch - first.begin());
  // Both differ after `common` characters, within a name: the ancestor ends
  // at the slash before that name.
  const std::size_t slash = first.rfind('/', common - 1);
  return slash == 0 ? kRoot : first.substr(0, slash);
}

// The path of the parent of `path`, which is not the root. A path with no
// slash, which no node of the stage has, has the root for its parent.
std::string_view ParentOf(std::string_view path) {
  const std::size_t slash = path.rfind('/');
  return slash == 0 || slash == std::string_view::npos ? kRoot
                                                       : path.substr(0, slash);
}

// A node of `kind` named `path`, with no bytes and no children.
MemoryNode NodeOf(NodeKind kind, std::string_view path) {
  MemoryNode node;
  node.kind = kind;
  node.path = std::string(path);
  return node;
}

// Whether `lhs` comes before `rhs` among the children of a node: by
// maximum, then by minimum, the largest first, then by path.
bool IsLarger(const MemoryNode& lhs, const MemoryNode& rhs) {
  const contract::metric::ByteRange left = lhs.bytes.total();
  const contract::metric::ByteRange right = rhs.bytes.total();
  if (left.maximum != right.maximum) {
    return left.maximum > right.maximum;
  }
  if (left.minimum != right.minimum) {
    return left.minimum > right.minimum;
  }
  return lhs.path < rhs.path;
}

// The nodes of the tree as they are built, each with its own bytes only
// until Finish. The first is the root.
class Drafts {
 public:
  Drafts() {
    nodes_.push_back(NodeOf(NodeKind::kStage, kRoot));
    parents_.emplace_back();
    stage_.emplace(std::string(kRoot), NodeIndex(0));
  }

  // The node of the stage at `path`, made with its ancestors when it has
  // none yet.
  MemoryNode& StageNode(std::string_view path) UMBRA_LIFETIMEBOUND {
    return nodes_.at(StageIndex(path).Position());
  }

  // Adds `node` as a child of the node of the stage at `parent`.
  void AddPlaced(std::string_view parent, MemoryNode node) {
    Add(StageIndex(parent), std::move(node));
  }

  // The nodes, each with the bytes of its subtree, and its children in
  // order.
  std::vector<MemoryNode> Finish() && {
    for (std::size_t position = nodes_.size() - 1; position > 0; --position) {
      const NodeIndex parent = parents_.at(position).value_or(NodeIndex(0));
      nodes_.at(parent.Position()).bytes += nodes_.at(position).bytes;
    }
    for (MemoryNode& node : nodes_) {
      std::ranges::sort(node.children, [this](NodeIndex lhs, NodeIndex rhs) {
        return IsLarger(nodes_.at(lhs.Position()), nodes_.at(rhs.Position()));
      });
    }
    return std::move(nodes_);
  }

 private:
  // See StageNode. The missing ancestors are found from `path` up, then made
  // from the highest down.
  NodeIndex StageIndex(std::string_view path) {
    std::vector<std::string_view> missing;
    auto found = stage_.find(path);
    for (; found == stage_.end(); found = stage_.find(path)) {
      missing.push_back(path);
      path = ParentOf(path);
    }
    NodeIndex index = found->second;
    for (const std::string_view ancestor : missing | std::views::reverse) {
      index = Add(index, NodeOf(NodeKind::kStage, ancestor));
      stage_.emplace(std::string(ancestor), index);
    }
    return index;
  }

  // Adds `node` as a child of the node at `parent`, and gives its index.
  NodeIndex Add(NodeIndex parent, MemoryNode node) {
    const NodeIndex index(nodes_.size());
    nodes_.push_back(std::move(node));
    parents_.emplace_back(parent);
    nodes_.at(parent.Position()).children.push_back(index);
    return index;
  }

  // See the class.
  std::vector<MemoryNode> nodes_;
  // The parent of each node, and none for the root.
  std::vector<std::optional<NodeIndex>> parents_;
  // The index of each node of the stage, by its path.
  std::map<std::string, NodeIndex, std::less<>> stage_;
};

// Where one prim of the estimate is placed, and which of its users it names.
struct Placement {
  // The path of the node it counts in.
  std::string place;
  // The first kNamedUsers prims that use it, or of its instances.
  std::vector<std::string> named;
};

// When a prim is placed: those placed by their own paths first, then the
// materials, placed by the prototypes, then the textures, placed by the
// materials and the lights.
enum class Pass : std::uint8_t {
  // The meshes, the lights and the cameras, by their own paths.
  kOwn,
  // The materials, by the prototypes that bind them.
  kMaterials,
  // The textures, by the materials and the lights that read them.
  kTextures,
};

// The pass of `prim`.
Pass PassOf(const PrimEstimate& prim) {
  if (std::holds_alternative<contract::prim::MaterialId>(prim.prim)) {
    return Pass::kMaterials;
  }
  if (std::holds_alternative<contract::prim::TextureId>(prim.prim)) {
    return Pass::kTextures;
  }
  return Pass::kOwn;
}

// Whether `prim` is a texture, which is never the node of its path: that is
// its file's.
bool IsTexture(const PrimEstimate& prim) {
  return PassOf(prim) == Pass::kTextures;
}

// The positions of the prims of an estimate, by their keys.
using PrimPositions = std::map<PrimKey, std::size_t>;

// The places that a stage gives, by the positions of their prims.
using PlacesByPosition = std::map<std::size_t, const Places*>;

// The positions of the prims of `estimate`.
PrimPositions PositionsOf(const MemoryEstimate& estimate) {
  PrimPositions positions;
  for (std::size_t position = 0; position < estimate.prims.size(); ++position) {
    positions.emplace(estimate.prims.at(position).prim, position);
  }
  return positions;
}

// The places of `stage`, by the positions of their prims. Fails when a place
// is not an absolute path, or names no prim of `positions`.
std::expected<PlacesByPosition, Error> PlacesOf(
    const StagePaths& stage, const PrimPositions& positions) {
  PlacesByPosition places;
  for (const PrimPlaces& prim : stage.places) {
    const auto position = positions.find(prim.prim);
    if (position == positions.end()) {
      return std::unexpected(
          Error(ErrorCode::kInvalidArgument,
                "a place names a prim the estimate has not"));
    }
    if (!IsStagePath(prim.places.ancestor())) {
      return std::unexpected(Error(
          ErrorCode::kInvalidArgument,
          std::format("the place \"{}\" is not an absolute path of the stage",
                      prim.places.ancestor())));
    }
    places.emplace(position->second, &prim.places);
  }
  return places;
}

// The placement of `prim`, by its own places, or its own path. A prim whose
// path is not one of the stage, such as a texture's file, is at the root.
Placement OwnPlacement(const PrimEstimate& prim,
                       const Places* UMBRA_NULLABLE places) {
  if (places != nullptr) {
    return {
        .place = places->ancestor(),
        .named = {places->named().begin(), places->named().end()},
    };
  }
  const bool is_own = IsStagePath(prim.path) && !IsTexture(prim);
  return {.place = is_own ? prim.path : std::string(kRoot), .named = {}};
}

// The prims of an estimate, and the placement of each placed so far.
struct Placing {
  // The position of each prim, by its key.
  PrimPositions positions;
  // The places the stage gives, by the positions of their prims.
  PlacesByPosition places;
  // The placement of each prim, by its position, once it is placed.
  std::vector<std::optional<Placement>> placements;
};

// The placement of `prim` by its users, whose placements are among
// `placing`'s. Fails when a user is no prim of the estimate, or is not
// placed yet.
std::expected<Placement, Error> UsersPlacement(
    const PrimEstimate& prim, const Placing& placing,
    const std::vector<PrimEstimate>& prims) {
  Placement placement;
  for (const PrimKey& user : prim.users) {
    const auto position = placing.positions.find(user);
    const std::optional<Placement>* const placed =
        position == placing.positions.end()
            ? nullptr
            : &placing.placements.at(position->second);
    if (placed == nullptr || !placed->has_value()) {
      return std::unexpected(Error(
          ErrorCode::kInvalidArgument,
          std::format(
              "a user of {} is no prim of the estimate, or one placed after it",
              prim.path)));
    }
    const std::string& place = (*placed)->place;
    placement.place = placement.place.empty()
                          ? place
                          : std::string(CommonAncestor(placement.place, place));
    if (placement.named.size() < kNamedUsers.Value()) {
      placement.named.push_back(prims.at(position->second).path);
    }
  }
  return placement;
}

// Places the prim at `position` among `prims`.
std::expected<void, Error> Place(const std::vector<PrimEstimate>& prims,
                                 std::size_t position, Placing& placing) {
  const PrimEstimate& prim = prims.at(position);
  if (PassOf(prim) == Pass::kOwn || prim.users.empty()) {
    const auto own = placing.places.find(position);
    placing.placements.at(position) =
        OwnPlacement(prim, own == placing.places.end() ? nullptr : own->second);
    return {};
  }
  return UsersPlacement(prim, placing, prims)
      .transform([&placing, position](Placement placement) {
        placing.placements.at(position) = std::move(placement);
      });
}

// Places every prim of `prims` of `pass`.
std::expected<void, Error> PlacePass(const std::vector<PrimEstimate>& prims,
                                     Pass pass, Placing& placing) {
  for (std::size_t position = 0; position < prims.size(); ++position) {
    if (PassOf(prims.at(position)) != pass) {
      continue;
    }
    if (auto placed = Place(prims, position, placing); !placed.has_value()) {
      return placed;
    }
  }
  return {};
}

// The placement of each prim of `estimate`, in its order (see the top of
// this file).
std::expected<std::vector<Placement>, Error> PlacementsOf(
    const MemoryEstimate& estimate, const StagePaths& stage) {
  Placing placing{
      .positions = PositionsOf(estimate),
      .places = {},
      .placements =
          std::vector<std::optional<Placement>>(estimate.prims.size()),
  };
  auto places = PlacesOf(stage, placing.positions);
  if (!places.has_value()) {
    return std::unexpected(places.error());
  }
  placing.places = std::move(*places);
  for (const Pass pass : {Pass::kOwn, Pass::kMaterials, Pass::kTextures}) {
    if (auto placed = PlacePass(estimate.prims, pass, placing);
        !placed.has_value()) {
      return std::unexpected(placed.error());
    }
  }
  // Every prim is of a pass, so each has its placement.
  std::vector<Placement> placed;
  placed.reserve(placing.placements.size());
  for (std::optional<Placement>& placement : placing.placements) {
    placed.push_back(std::move(placement).value_or(Placement{}));
  }
  return placed;
}

// Gives `node` the figures of `prim`, placed by `placement`, and adds its
// bytes. It names users only when it is at the root or at `default_prim`.
void Describe(const PrimEstimate& prim, Placement placement,
              std::string_view default_prim, MemoryNode& node) {
  node.prim = prim.prim;
  node.bytes += prim.bytes;
  node.triangles = prim.triangles;
  const auto users = prim.users.size();
  if (PassOf(prim) != Pass::kOwn && users > 1) {
    node.users = contract::metric::PrimCount(users);
  }
  if (prim.instances.Value() > 1) {
    node.instances = prim.instances;
  }
  const bool is_shared = node.users.Value() > 1 || node.instances.Value() > 1;
  const bool is_at_top =
      placement.place == kRoot || placement.place == default_prim;
  if (is_shared && is_at_top) {
    node.named = std::move(placement.named);
  }
}

// Whether a child whose maximum is `maximum` is shown, as the `rank`th
// largest child of its parent, of whom the `few` largest are shown. A child
// whose maximum reaches `threshold` is always shown.
bool IsShown(base::quantity::Bytes maximum, NodeCount rank, NodeCount few,
             base::quantity::Bytes threshold) {
  return maximum >= threshold || rank < few;
}

// Adds to `cut` the children of `node`, a node of `tree`, as the children of
// the node at `parent`: those shown, and the rest folded into one. The
// kShownChildren largest are shown when `node` reaches `threshold`. Gives the
// pairs of each shown child's index in `tree` and in `cut`.
std::vector<std::pair<NodeIndex, NodeIndex>> CutChildren(
    const MemoryTree& tree, const MemoryNode& node, NodeIndex parent,
    base::quantity::Bytes threshold, MemoryTree& cut) {
  const NodeCount few =
      node.bytes.total().maximum >= threshold ? kShownChildren : NodeCount(0);
  std::vector<std::pair<NodeIndex, NodeIndex>> shown;
  MemoryNode rest = NodeOf(NodeKind::kRest, node.path);
  NodeCount rank;
  for (const NodeIndex child : node.children) {
    const MemoryNode& kept = tree.at(child);
    if (IsShown(kept.bytes.total().maximum, rank, few, threshold)) {
      const NodeIndex index(cut.nodes.size());
      cut.nodes.push_back(kept);
      cut.nodes.back().children.clear();
      cut.nodes.at(parent.Position()).children.push_back(index);
      shown.emplace_back(child, index);
    } else {
      rest.bytes += kept.bytes;
      rest.folded += NodeCount(1);
    }
    rank += NodeCount(1);
  }
  if (rest.folded.Value() > 0) {
    cut.nodes.at(parent.Position()).children.emplace_back(cut.nodes.size());
    cut.nodes.push_back(std::move(rest));
  }
  return shown;
}

}  // namespace

void Places::Add(std::string_view path) {
  ancestor_ = ancestor_.empty() ? std::string(path)
                                : std::string(CommonAncestor(ancestor_, path));
  if (named_.size() < kNamedUsers.Value()) {
    named_.emplace_back(path);
  }
}

contract::metric::RangeByKind MemoryTree::ByKind() const {
  contract::metric::RangeByKind kinds = root().bytes;
  kinds += not_of_a_prim.bytes;
  return kinds;
}

std::expected<MemoryTree, Error> BuildMemoryTree(const MemoryEstimate& estimate,
                                                 const StagePaths& stage) {
  auto placements = PlacementsOf(estimate, stage);
  if (!placements.has_value()) {
    return std::unexpected(placements.error());
  }
  Drafts drafts;
  for (std::size_t position = 0; position < estimate.prims.size(); ++position) {
    const PrimEstimate& prim = estimate.prims.at(position);
    Placement& placement = placements->at(position);
    const std::string place = placement.place;
    if (place == prim.path && !IsTexture(prim)) {
      Describe(prim, std::move(placement), stage.default_prim,
               drafts.StageNode(place));
      continue;
    }
    MemoryNode node = NodeOf(NodeKind::kPlaced, prim.path);
    Describe(prim, std::move(placement), stage.default_prim, node);
    drafts.AddPlaced(place, std::move(node));
  }
  MemoryNode not_of_a_prim = NodeOf(NodeKind::kNotOfAPrim, "");
  not_of_a_prim.bytes = estimate.unowned;
  return MemoryTree{
      .nodes = std::move(drafts).Finish(),
      .not_of_a_prim = std::move(not_of_a_prim),
  };
}

MemoryTree CutForDisplay(const MemoryTree& tree) {
  // A maximum reaches the share when it is at least the share of the whole,
  // rounded up to a whole byte.
  const auto whole = static_cast<double>(tree.ByKind().total().maximum.Value());
  const base::quantity::Bytes threshold(static_cast<std::uint64_t>(
      std::ceil(whole * static_cast<double>(kShownShare.Value()))));
  MemoryTree cut{
      .nodes = {tree.root()},
      .not_of_a_prim = tree.not_of_a_prim,
  };
  cut.nodes.front().children.clear();
  // The shown nodes whose children are still to cut: each one's index in
  // `tree`, and in `cut`.
  std::deque<std::pair<NodeIndex, NodeIndex>> pending = {
      {NodeIndex(0), NodeIndex(0)},
  };
  while (!pending.empty()) {
    const auto [in_tree, in_cut] = pending.front();
    pending.pop_front();
    for (const auto& shown :
         CutChildren(tree, tree.at(in_tree), in_cut, threshold, cut)) {
      pending.push_back(shown);
    }
  }
  return cut;
}

std::string NameOf(const MemoryNode& node) {
  switch (node.kind) {
    case NodeKind::kNotOfAPrim:
      return "not of a prim";
    case NodeKind::kRest:
      return std::format("the rest of {}", node.path);
    case NodeKind::kStage:
    case NodeKind::kPlaced:
      return node.path;
  }
  return node.path;
}

std::string NoteOf(const MemoryNode& node) {
  std::string note;
  std::size_t count = 0;
  if (node.users.Value() > 1) {
    count = static_cast<std::size_t>(node.users.Value());
    note = std::format("shared by {} prims", count);
  } else if (node.instances.Value() > 1) {
    count = static_cast<std::size_t>(node.instances.Value());
    note = std::format("{} instances", count);
  } else {
    return note;
  }
  for (std::size_t named = 0; named < node.named.size(); ++named) {
    note += std::format("{}{}", named == 0 ? ": " : ", ", node.named.at(named));
  }
  if (!node.named.empty() && count > node.named.size()) {
    note += std::format(" and {} more", count - node.named.size());
  }
  return note;
}

}  // namespace umbra::device::pipeline
