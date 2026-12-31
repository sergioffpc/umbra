// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Fields that the reader's tests write themselves, in the layout of Open PGL's
// openpgl/surfacefieldexport.h. A written field holds regions of the test's
// own choosing: one lobe or many, of known widths, with no lobes at all, or
// with broken numbers.

#pragma once

#include <openpgl/surfacefieldexport.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::guiding::testing {

// A lobe that a test writes: its direction, which need not have unit length,
// its weight, its width κ, and its distance.
struct LobeSpec {
  // Toward the middle of the lobe. The writer scales it to unit length.
  std::array<float, 3> direction = {0, 0, 1};
  // Its share of the region.
  float weight = 1;
  // κ, the width: 0 for the whole sphere, larger for narrower.
  float kappa = 0;
  // From the pivot to where the light comes from. Infinite turns nothing.
  float distance = std::numeric_limits<float>::infinity();
};

// A region that a test writes.
struct RegionSpec {
  // The point that the lobes' distances start from.
  std::array<float, 3> pivot = {0, 0, 0};
  // The lobes, whose weights add up to 1, or none.
  std::vector<LobeSpec> lobes;
};

// The lobe of `spec`, as Open PGL writes it: of unit length, with its
// normalization and e^(-2κ) computed in double precision.
inline PGLSurfaceFieldLobe LobeOf(const LobeSpec& spec) {
  const double length = std::hypot(static_cast<double>(spec.direction[0]),
                                   static_cast<double>(spec.direction[1]),
                                   static_cast<double>(spec.direction[2]));
  const auto kappa = static_cast<double>(spec.kappa);
  const double normalization =
      kappa == 0 ? 1 / (4 * std::numbers::pi)
                 : kappa / (2 * std::numbers::pi * -std::expm1(-2 * kappa));
  PGLSurfaceFieldLobe lobe{};
  for (std::size_t axis = 0; axis < 3; ++axis) {
    std::span<float, 3>(lobe.direction)[axis] = static_cast<float>(
        static_cast<double>(spec.direction.at(axis)) / length);
  }
  lobe.weight = spec.weight;
  lobe.kappa = spec.kappa;
  lobe.normalization = static_cast<float>(normalization);
  lobe.eMinus2Kappa = static_cast<float>(std::exp(-2 * kappa));
  lobe.distance = spec.distance;
  return lobe;
}

// Copies `value` into `bytes` at `offset`.
template <typename T>
void Put(std::vector<std::byte>& bytes, std::size_t offset, const T& value) {
  const auto raw = std::bit_cast<std::array<std::byte, sizeof(T)>>(value);
  std::ranges::copy(raw, bytes.begin() + static_cast<std::ptrdiff_t>(offset));
}

// The element of type T at `offset` of `bytes`.
template <typename T>
T Get(std::span<const std::byte> bytes, std::size_t offset) {
  std::array<std::byte, sizeof(T)> raw{};
  std::ranges::copy(bytes.subspan(offset, sizeof(T)), raw.begin());
  return std::bit_cast<T>(raw);
}

// `offset` rounded up to a multiple of 64, as Open PGL places its arrays.
inline std::uint64_t AlignedUp(std::uint64_t offset) {
  return (offset + 63) & ~std::uint64_t{63};
}

// A field of the box from (-1, -1, -1) to (1, 1, 1), with the tree `nodes`
// and the regions `regions`. With PGL_SURFACE_FIELD_LOOKUP_NEAREST, each region
// lists every region as its neighbour, at its pivot, the region itself first.
inline std::vector<std::byte> FieldOf(
    const std::vector<PGLSurfaceFieldNode>& nodes,
    const std::vector<RegionSpec>& regions,
    PGLSurfaceFieldLookup lookup = PGL_SURFACE_FIELD_LOOKUP_REGION,
    std::uint32_t parallax = 0) {
  const auto region_count = static_cast<std::uint32_t>(regions.size());
  const std::uint32_t listed =
      lookup == PGL_SURFACE_FIELD_LOOKUP_REGION ? 0 : region_count;
  PGLSurfaceFieldHeader header{};
  header.numNodes = static_cast<std::uint32_t>(nodes.size());
  header.numRegions = region_count;
  header.numNeighbours = listed * region_count;
  for (const RegionSpec& region : regions) {
    header.numLobes += static_cast<std::uint32_t>(region.lobes.size());
  }
  header.lookup = lookup;
  header.parallax = parallax;
  std::ranges::fill(header.boundsLower, -1.0F);
  std::ranges::fill(header.boundsUpper, 1.0F);
  header.nodesOffset = AlignedUp(sizeof(header));
  header.regionsOffset = AlignedUp(
      header.nodesOffset + (header.numNodes * sizeof(PGLSurfaceFieldNode)));
  header.neighboursOffset =
      AlignedUp(header.regionsOffset +
                (header.numRegions * sizeof(PGLSurfaceFieldRegion)));
  header.lobesOffset =
      AlignedUp(header.neighboursOffset +
                (header.numNeighbours * sizeof(PGLSurfaceFieldNeighbour)));
  header.size =
      header.lobesOffset + (header.numLobes * sizeof(PGLSurfaceFieldLobe));

  std::vector<std::byte> bytes(header.size);
  Put(bytes, 0, header);
  for (std::size_t n = 0; n < nodes.size(); ++n) {
    Put(bytes, header.nodesOffset + (n * sizeof(PGLSurfaceFieldNode)),
        nodes[n]);
  }
  std::uint32_t lobe = 0;
  for (std::uint32_t r = 0; r < region_count; ++r) {
    const RegionSpec& region = regions[r];
    Put(bytes, header.regionsOffset + (r * sizeof(PGLSurfaceFieldRegion)),
        PGLSurfaceFieldRegion{
            .pivot = {region.pivot[0], region.pivot[1], region.pivot[2]},
            .firstLobe = lobe,
            .numLobes = static_cast<std::uint32_t>(region.lobes.size()),
            .firstNeighbour = r * listed,
            .numNeighbours = listed,
        });
    for (std::uint32_t i = 0; i < listed; ++i) {
      const std::uint32_t other = (r + i) % region_count;
      const std::array<float, 3>& at = regions[other].pivot;
      Put(bytes,
          header.neighboursOffset +
              (((r * listed) + i) * sizeof(PGLSurfaceFieldNeighbour)),
          PGLSurfaceFieldNeighbour{.position = {at[0], at[1], at[2]},
                                   .region = other});
    }
    for (const LobeSpec& spec : region.lobes) {
      Put(bytes, header.lobesOffset + (lobe * sizeof(PGLSurfaceFieldLobe)),
          LobeOf(spec));
      ++lobe;
    }
  }
  return bytes;
}

// The node of a leaf, of region `region`.
inline PGLSurfaceFieldNode Leaf(std::uint32_t region) {
  return {.splitPosition = 0, .axisAndIndex = (3U << 30U) | region};
}

// The node that cuts on `axis`, 0 to 2, at `position`, of children `first`
// and the one after it.
inline PGLSurfaceFieldNode CutAt(std::uint32_t axis, float position,
                                 std::uint32_t first) {
  return {.splitPosition = position, .axisAndIndex = (axis << 30U) | first};
}

// A field of the box from (-1, -1, -1) to (1, 1, 1), whose tree is one leaf,
// of the region `region`.
inline std::vector<std::byte> OneRegionField(
    const RegionSpec& region,
    PGLSurfaceFieldLookup lookup = PGL_SURFACE_FIELD_LOOKUP_REGION,
    std::uint32_t parallax = 0) {
  return FieldOf({Leaf(0)}, {region}, lookup, parallax);
}

}  // namespace umbra::render::backend::guiding::testing

UMBRA_ASSUME_NONNULL_END
