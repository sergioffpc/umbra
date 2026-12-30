// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A device's memory estimate laid out as a tree of the stage's prims, as `du`
// lays out a directory tree
// (docs/adr/0101-the-memory-a-scene-takes-is-checked-by-a-command-of-its-own-which-syncs-the-frame.md).
// This file owns the memory tree.
//
// The problem. A memory estimate
// (include/umbra/device/pipeline/memory_estimate.h) gives the bytes of each
// prim, one after another. A user who has to cut a frame's memory wants to know
// where in the scene it lies: under the city, or under the forest. A list of a
// million prims does not say that.
//
// The solution. Each prim of the estimate is placed at a path of the stage,
// and each path holds the bytes of the prims under it, its own included. The
// root, "/", holds every prim's bytes. The bytes that belong to no prim, such
// as the device film and the paths, are a node of their own, "not of a prim".
// The root and that node sum to the device's whole estimate:
//
//   /                                 3.1 GiB
//   ├ /World                          3.1 GiB
//   │ ├ /World/Forest                 2.0 GiB
//   │ │ ├ /World/Forest/Tree/Mesh     1.9 GiB   10000 instances
//   │ │ └ /tex/bark.exr                40 MiB   shared by 2 prims
//   │ └ /World/Car                    1.1 GiB
//   not of a prim                     400 MiB
//
// Where a prim is placed:
//
// - A mesh, a light or a camera is placed at its own path. A prototype that
//   the scene shows in many places is placed at the nearest common ancestor
//   of the paths of its instances, when the caller gives them. Its bytes count
//   once there, with the count of its instances.
// - A material is placed at the nearest common ancestor of the places of the
//   prototypes that bind it, and a texture at that of the materials and the
//   lights that read it. So an item that several prims share counts once, and
//   whole, in the part of the scene that uses it, with the count of its users.
//   Removing that part saves its bytes. A material or a texture that no prim
//   uses is placed at its own path, or at the root for a texture, whose path
//   is its file's.
// - An item placed at its own path is that path's node. One placed at another
//   path is a child of that path's node, named by its own path.
//
// The nearest common ancestor of /World/A/x and /World/A/y is /World/A. That
// of /World/A/x and /Props/y is the root. When an item's ancestor is the root,
// or the stage's default prim, its place says little, so its node names up to
// three of the prims that use it.
//
// The tree holds every prim. A view of it for a person shows the large nodes
// only, and folds the others into "the rest of <path>" (CutForDisplay).

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/frame_counts.h"
#include "umbra/contract/prim/instance.h"
#include "umbra/device/pipeline/memory_estimate.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::pipeline {

// The paths where one prim is shown, summed up as they are added: their
// nearest common ancestor, and the first few of them. A
// prototype of a million instances is summed up in a few strings, and never
// holds a million paths.
class Places {
 public:
  // Adds `path`, a prim's path in the stage ("/World/Forest/Tree_7").
  void Add(std::string_view path);

  // The nearest common ancestor of the paths, or the path itself when one
  // was added. It is empty when none was.
  [[nodiscard]] const std::string& ancestor() const UMBRA_LIFETIMEBOUND {
    return ancestor_;
  }
  // The first kNamedUsers paths, in the order they were added.
  [[nodiscard]] std::span<const std::string> named() const UMBRA_LIFETIMEBOUND {
    return named_;
  }

 private:
  // See ancestor.
  std::string ancestor_;
  // See named.
  std::vector<std::string> named_;
};

// Where the scene shows one prim of an estimate, when that is not its own
// path: the instances of a prototype.
struct PrimPlaces {
  // The prim, as the estimate names it.
  PrimKey prim;
  // The paths of its instances in the stage.
  Places places;
};

// What the tree reads of the stage, besides the estimate.
struct StagePaths {
  // The path of the stage's default prim ("/World"), or empty when it has
  // none.
  std::string default_prim;
  // The places of the prims shown elsewhere than at their own path, each
  // prim at most once. A prim with none is placed at its own path.
  std::vector<PrimPlaces> places;
};

// What a node of the tree is.
enum class NodeKind : std::uint8_t {
  // A path of the stage. It may be an item of the estimate too, placed at
  // its own path.
  kStage,
  // An item of the estimate placed at another path than its own, as a child
  // of that path's node: a shared material or texture, or an instanced
  // prototype.
  kPlaced,
  // The bytes of no prim.
  kNotOfAPrim,
  // The children of a node that a view folds into one (CutForDisplay).
  kRest,
};

// Is the tag of the nodes of a memory tree.
struct MemoryTreeNode {
  // Nodes are counted in 64 bits.
  using Rep = std::uint64_t;
};
// A node's position among the nodes of its tree.
using NodeIndex = base::quantity::Index<MemoryTreeNode>;
// How many nodes there are.
using NodeCount = base::quantity::Count<MemoryTreeNode>;

// A node of the tree.
struct MemoryNode {
  // What it is.
  NodeKind kind = NodeKind::kStage;
  // The path it is named by: its path in the stage, or an item's path. A
  // texture's is its file's. Of a kRest node, the path of the node whose
  // children it folds. Of the kNotOfAPrim node, empty.
  std::string path;
  // The item of the estimate it holds, if any.
  std::optional<PrimKey> prim;
  // Its bytes and those of every node under it, by kind.
  contract::metric::RangeByKind bytes;
  // The prims that use its item: more than 1 for an item that they share,
  // and 0 otherwise.
  contract::metric::PrimCount users;
  // The places where the scene shows its item, more than 1 for an
  // instanced prototype or light, and 0 otherwise.
  contract::prim::InstanceCount instances;
  // Up to kNamedUsers prims that use its item, or instances of it, when it
  // is placed at the root or at the default prim. Empty otherwise.
  std::vector<std::string> named;
  // The triangles of its mesh, as the device holds them, after dicing. None
  // for a node that holds no mesh.
  std::optional<contract::metric::TriangleCount> triangles;
  // The nodes a kRest node folds. 0 for the other kinds.
  NodeCount folded;
  // The frame whose range the node holds, by its position among the frames
  // checked. A tree of one frame holds 0 in every node. A tree merged over
  // several frames holds each node's frame of the largest maximum
  // (include/umbra/device/pipeline/memory_check.h, MergeFrames).
  base::quantity::FrameIndex frame;
  // The nodes under it, by their positions in the tree, the largest maximum
  // first.
  std::vector<NodeIndex> children;
};

// A device's estimate as a tree (see the top of this file).
struct MemoryTree {
  // Every node of the stage. The first is the root, "/", and each node comes
  // before its children.
  std::vector<MemoryNode> nodes;
  // The bytes of no prim, by kind.
  MemoryNode not_of_a_prim;

  // The root of the stage, "/". A tree that BuildMemoryTree or
  // CutForDisplay gives always has it.
  [[nodiscard]] const MemoryNode& root() const UMBRA_LIFETIMEBOUND {
    return nodes.at(0);
  }
  // The node at `index`.
  [[nodiscard]] const MemoryNode& at(NodeIndex index) const
      UMBRA_LIFETIMEBOUND {
    return nodes.at(index.Position());
  }

  // The bytes of the root and of no prim, by kind: the device's whole
  // estimate.
  [[nodiscard]] contract::metric::RangeByKind ByKind() const;
};

// The most users or instances a node names.
inline constexpr contract::metric::PrimCount kNamedUsers{3};
// The share of the device's whole maximum that a node's maximum reaches to
// be shown by CutForDisplay, whatever its size among its siblings.
inline constexpr base::quantity::Fraction kShownShare{0.01F};
// The largest children of a node that CutForDisplay shows whatever their
// size, when the node reaches kShownShare.
inline constexpr NodeCount kShownChildren{5};

// The tree of `estimate`, whose prims are placed by their paths and by
// `stage` (see the top of this file). Fails with kInvalidArgument when a
// place is not an absolute path, or names a prim that the estimate has not,
// and when a prim's user is no prim of the estimate, or one of a kind placed
// after it.
[[nodiscard]] std::expected<MemoryTree, base::core::Error> BuildMemoryTree(
    const MemoryEstimate& estimate, const StagePaths& stage);

// `tree` as a person reads it. Under a shown node, a child is shown when its
// maximum is at least kShownShare of the tree's whole maximum, or when it is
// among the kShownChildren largest children of a node that reaches that share
// itself. A node below the share shows none of its children, since none of
// them reaches it, so a deep stage does not show its whole depth. The other
// children fold into one kRest node, whose bytes are their sum. So every node's
// bytes still sum its children's and its own, and the root and the bytes of no
// prim still sum to the whole.
[[nodiscard]] MemoryTree CutForDisplay(const MemoryTree& tree);

// The name of `node` for a person: its path, "not of a prim", or "the rest of
// <path>".
[[nodiscard]] std::string NameOf(const MemoryNode& node);

// What `node` is shared by, for a person: "shared by 2 prims" for an item that
// several prims use, "10000 instances" for an instanced prototype, followed by
// the prims it names, if any ("shared by 4 prims: /A/x, /B/y, /C/z and 1
// more"). Empty for a node of neither.
[[nodiscard]] std::string NoteOf(const MemoryNode& node);

}  // namespace umbra::device::pipeline

UMBRA_ASSUME_NONNULL_END
