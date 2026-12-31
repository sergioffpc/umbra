// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The arrays a guiding field is made of, laid out as Open PGL's
// openpgl/surfacefieldexport.h lays them out: the nodes of the tree, the
// regions, and the neighbours of each region. The lobes, and what a field, a
// region and a lobe are, belong to
// include/umbra/render/backend/guiding/guiding_field.h. Each element has the
// size and the order of numbers of Open PGL's, so a device copies the arrays as
// they are; the reader's tests check them, and the numbers of Lookup and
// kMostLobes, against Open PGL's header. The code is single-source
// (include/umbra/base/core/single_source.h).

#pragma once

#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/index.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::guiding {

// The tag that makes an index one of the tree's nodes. Node 0 is the root.
struct NodeTag {
  using Rep = std::uint32_t;
};

// The tag that makes an index one of the field's regions.
struct RegionTag {
  using Rep = std::uint32_t;
};

// The tag that makes an index or a count one of the neighbours, which the
// regions list one region's after another's.
struct NeighbourTag {
  using Rep = std::uint32_t;
};

// The tag that makes an index or a count one of the lobes, which the regions
// hold one region's after another's.
struct LobeTag {
  using Rep = std::uint32_t;
};

// A node of the tree, by its position in the array.
using NodeIndex = base::quantity::Index<NodeTag>;
// A region, by its position in the array.
using RegionIndex = base::quantity::Index<RegionTag>;
// A neighbour, by its position in the array.
using NeighbourIndex = base::quantity::Index<NeighbourTag>;
// A lobe, by its position in the array.
using LobeIndex = base::quantity::Index<LobeTag>;
// A number of neighbours.
using NeighbourCount = base::quantity::Count<NeighbourTag>;
// A number of lobes.
using LobeCount = base::quantity::Count<LobeTag>;

// The most lobes a region holds, Open PGL's PGL_VMM_MAX_COMPONENTS.
inline constexpr LobeCount kMostLobes{32};
// The most neighbours a region lists, itself among them.
inline constexpr NeighbourCount kMostNeighbours{8};
// Among how many of the nearest regions a point chooses.
inline constexpr NeighbourCount kNearestChoices{4};

// What a node does with a point: it cuts on the axis x, y or z, or it is a
// leaf. The numbers are those of the top 2 bits of Open PGL's node.
enum class Cut : std::uint8_t {
  // Cuts on x.
  kX = 0,
  // Cuts on y.
  kY = 1,
  // Cuts on z.
  kZ = 2,
  // Cuts nothing, and names a region.
  kLeaf = 3,
};

// A node of the tree, laid out as Open PGL's: a position and one number that
// holds both what the node does and an index.
class Node {
 public:
  // The node of `split` and `bits`, as Open PGL writes them: the top 2 bits
  // of `bits` are a Cut, and the low 30 bits an index.
  UMBRA_HOST_DEVICE constexpr Node(float split, std::uint32_t bits)
      : split_(split), bits_(bits) {}

  // What the node does.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Cut cut() const UMBRA_NONBLOCKING {
    return static_cast<Cut>(bits_ >> kIndexBits);
  }

  // Where a node that cuts does: a point at or above it goes to the second
  // child, and a point below it to the first.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr float split() const
      UMBRA_NONBLOCKING {
    return split_;
  }

  // The first child of a node that cuts. The second follows it.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr NodeIndex first_child() const
      UMBRA_NONBLOCKING {
    return NodeIndex(bits_ & kIndexMask);
  }

  // The region of a leaf.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr RegionIndex region() const
      UMBRA_NONBLOCKING {
    return RegionIndex(bits_ & kIndexMask);
  }

 private:
  // How many of the low bits hold the index.
  static constexpr std::uint32_t kIndexBits = 30;
  // The low bits that hold the index.
  static constexpr std::uint32_t kIndexMask = (1U << kIndexBits) - 1U;

  // See split().
  float split_;
  // A Cut in the top 2 bits, and an index in the low 30.
  std::uint32_t bits_;
};

// A region of the field: its lobes, and the regions near it.
struct Region {
  // The point that the lobes' means and distances start from.
  base::math::Pointf<base::math::World> pivot;
  // Its first lobe. The others follow it.
  LobeIndex first_lobe;
  // How many lobes it holds, at most kMostLobes. 0 when it has no answer.
  LobeCount lobe_count;
  // Its first neighbour. The others follow it.
  NeighbourIndex first_neighbour;
  // How many neighbours it lists, at most kMostNeighbours. 0 when the field
  // reads the region of the point.
  NeighbourCount neighbour_count;
};

// A region near another one, and where it lies.
struct Neighbour {
  // The point that the distance to the region is measured to. It is not the
  // region's pivot.
  base::math::Pointf<base::math::World> position;
  // The region.
  RegionIndex region;
};

// How a field chooses the region that answers at a point. The numbers are
// those of Open PGL's PGLSurfaceFieldLookup.
enum class Lookup : std::uint8_t {
  // The region that holds the point answers.
  kRegion = 0,
  // One of the kNearestChoices regions nearest to the point answers.
  kNearest = 1,
};

// Whether a field's lobes turn toward the point. The numbers are those of
// Open PGL's header.
enum class Parallax : std::uint8_t {
  // The means stay as they are.
  kFixed = 0,
  // The means turn toward the point, by their distances.
  kTurned = 1,
};

}  // namespace umbra::render::backend::guiding

UMBRA_ASSUME_NONNULL_END
