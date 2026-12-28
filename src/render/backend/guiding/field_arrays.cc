// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How FieldArrays reads the bytes of a field. It reads the header first, and
// checks where the arrays lie. Then it reads the lobes, the neighbours, the
// regions and the nodes, in that order, so that each check can look at the
// arrays that a later one names. The bytes are copied into each element whole,
// never cast in place: they need not lie where a float may be read.
//
// Each element of the bytes is read into a struct of plain numbers laid out as
// Open PGL's (openpgl/surfacefieldexport.h), and becomes an element of umbra's
// once it is checked. The peak and the spread of a lobe are computed again
// from its κ, in double precision: Open PGL computes them in floats, with an
// approximate exponential, and the computed ones add up to 1 more closely.

#include "umbra/render/backend/guiding/field_arrays.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/guiding/chosen_region.h"
#include "umbra/render/backend/guiding/field_layout.h"
#include "umbra/render/backend/guiding/guiding_field.h"

namespace umbra::render::backend::guiding {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::math::World;

// Open PGL's PGLSurfaceFieldHeader.
struct RawHeader {
  std::uint64_t size;
  std::uint64_t nodes_offset;
  std::uint64_t regions_offset;
  std::uint64_t neighbours_offset;
  std::uint64_t lobes_offset;
  std::uint32_t node_count;
  std::uint32_t region_count;
  std::uint32_t neighbour_count;
  std::uint32_t lobe_count;
  std::uint32_t lookup;
  std::uint32_t parallax;
  std::array<float, 3> lower;
  std::array<float, 3> upper;
};

// Open PGL's PGLSurfaceFieldNode.
struct RawNode {
  float split;
  std::uint32_t bits;
};

// Open PGL's PGLSurfaceFieldRegion.
struct RawRegion {
  std::array<float, 3> pivot;
  std::uint32_t first_lobe;
  std::uint32_t lobe_count;
  std::uint32_t first_neighbour;
  std::uint32_t neighbour_count;
};

// Open PGL's PGLSurfaceFieldNeighbour.
struct RawNeighbour {
  std::array<float, 3> position;
  std::uint32_t region;
};

// Open PGL's PGLSurfaceFieldLobe.
struct RawLobe {
  std::array<float, 3> direction;
  float weight;
  float kappa;
  float normalization;
  float e_minus_2_kappa;
  float distance;
};

static_assert(sizeof(RawHeader) == 88 && sizeof(RawNode) == 8 &&
                  sizeof(RawRegion) == 28 && sizeof(RawNeighbour) == 16 &&
                  sizeof(RawLobe) == 32,
              "the structs have Open PGL's sizes, without padding");
static_assert(sizeof(Node) == sizeof(RawNode) &&
                  sizeof(Region) == sizeof(RawRegion) &&
                  sizeof(Neighbour) == sizeof(RawNeighbour) &&
                  sizeof(Lobe) == sizeof(RawLobe),
              "umbra's elements have Open PGL's sizes");

// The error of bytes that break a rule, for `what`.
std::unexpected<Error> Broken(std::string_view what) {
  return std::unexpected(Error(ErrorCode::kInvalidArgument,
                               std::format("guiding field: {}", what)));
}

// The element `element` of type T of the array at `offset` of `bytes`, which
// holds it.
template <typename T>
T ElementAt(std::span<const std::byte> bytes, std::uint64_t offset,
            std::uint64_t element) {
  std::array<std::byte, sizeof(T)> raw{};
  std::ranges::copy(bytes.subspan(offset + (element * sizeof(T)), sizeof(T)),
                    raw.begin());
  return std::bit_cast<T>(raw);
}

// The point of the three numbers `xyz`.
base::math::Pointf<World> PointOf(const std::array<float, 3>& xyz) {
  return {std::get<0>(xyz), std::get<1>(xyz), std::get<2>(xyz)};
}

// The vector of the three numbers `xyz`.
base::math::Vectorf<World> VectorOf(const std::array<float, 3>& xyz) {
  return {std::get<0>(xyz), std::get<1>(xyz), std::get<2>(xyz)};
}

// Whether `start` and `count` name elements of an array of `size`, in
// integers wide enough that the sum does not wrap.
bool IsWithin(std::uint64_t start, std::uint64_t count, std::uint64_t size) {
  return start <= size && count <= size - start;
}

// Why the arrays of `header` do not lie inside `size` bytes, each after the
// header and before the next, or empty when they do.
std::string MisplacedArrayOf(const RawHeader& header, std::uint64_t size) {
  const std::array<std::uint64_t, 4> offsets = {
      header.nodes_offset,
      header.regions_offset,
      header.neighbours_offset,
      header.lobes_offset,
  };
  const std::array<std::uint64_t, 4> lengths = {
      std::uint64_t{header.node_count} * sizeof(RawNode),
      std::uint64_t{header.region_count} * sizeof(RawRegion),
      std::uint64_t{header.neighbour_count} * sizeof(RawNeighbour),
      std::uint64_t{header.lobe_count} * sizeof(RawLobe),
  };
  constexpr std::array<std::string_view, 4> kNames = {
      "nodes",
      "regions",
      "neighbours",
      "lobes",
  };
  std::uint64_t start = sizeof(RawHeader);
  for (std::size_t i = 0; i < offsets.size(); ++i) {
    if (offsets.at(i) < start ||
        !IsWithin(offsets.at(i), lengths.at(i), size)) {
      return std::format(
          "the {} do not lie after the {} and inside the {} "
          "bytes",
          kNames.at(i), i == 0 ? "header" : kNames.at(i - 1), size);
    }
    start = offsets.at(i) + lengths.at(i);
  }
  return {};
}

// The header of `bytes`, once its numbers keep the rules.
std::expected<RawHeader, Error> HeaderOf(std::span<const std::byte> bytes) {
  if (bytes.size() < sizeof(RawHeader)) {
    return Broken(std::format("{} bytes hold no header", bytes.size()));
  }
  const auto header = ElementAt<RawHeader>(bytes, 0, 0);
  if (header.size != bytes.size()) {
    return Broken(std::format("the header says {} bytes, and there are {}",
                              header.size, bytes.size()));
  }
  if (const std::string misplaced = MisplacedArrayOf(header, header.size);
      !misplaced.empty()) {
    return Broken(misplaced);
  }
  if (header.lookup > static_cast<std::uint32_t>(Lookup::kNearest)) {
    return Broken(std::format("its lookup {} is not read", header.lookup));
  }
  if (header.parallax > static_cast<std::uint32_t>(Parallax::kTurned)) {
    return Broken(
        std::format("its parallax {} is neither 0 nor 1", header.parallax));
  }
  const base::math::Pointf<World> lower = PointOf(header.lower);
  const base::math::Pointf<World> upper = PointOf(header.upper);
  if (!base::math::IsFinite(lower) || !base::math::IsFinite(upper) ||
      lower.x() > upper.x() || lower.y() > upper.y() || lower.z() > upper.z()) {
    return Broken("its box is not finite, or is inside out");
  }
  if (header.node_count == 0) {
    return Broken("its tree has no node");
  }
  return header;
}

// κ / (2π (1 − e^(−2κ))), or 1/(4π) when κ is 0.
double PeakOf(double kappa) {
  return kappa == 0 ? 1 / (4 * std::numbers::pi)
                    : kappa / (2 * std::numbers::pi * -std::expm1(-2 * kappa));
}

// Whether `stored` lies within kLobeTolerance of `exact`, as a share of it,
// or within the rounding of a float of about 1.
bool IsNear(float stored, double exact) {
  return std::abs(static_cast<double>(stored) - exact) <=
         (kLobeTolerance * exact) + 1e-7;
}

// Why `raw` breaks a rule of a lobe whose κ may be at most `max_kappa`, or
// empty when it keeps them.
std::string BrokenRuleOf(const RawLobe& raw, float max_kappa) {
  const base::math::Vectorf<World> mean = VectorOf(raw.direction);
  if (!base::math::IsUnitLength(mean)) {
    return "its mean does not have length 1";
  }
  if (!base::math::IsWithinUnit(raw.weight)) {
    return "its weight does not lie in [0, 1]";
  }
  if (!base::math::IsFinite(raw.kappa) || raw.kappa < 0) {
    return "its kappa is not finite and at least 0";
  }
  if (raw.kappa > max_kappa) {
    return std::format("its kappa {} is above the maximum {}", raw.kappa,
                       max_kappa);
  }
  const auto kappa = static_cast<double>(raw.kappa);
  if (!IsNear(raw.normalization, PeakOf(kappa))) {
    return "its normalization is not the one its kappa gives";
  }
  if (!IsNear(raw.e_minus_2_kappa, std::exp(-2 * kappa))) {
    return "its e^(-2 kappa) is not the one its kappa gives";
  }
  if (std::isnan(raw.distance)) {
    return "its distance is not a number";
  }
  if (raw.distance < 0) {
    return std::format("its distance {} is below 0", raw.distance);
  }
  return {};
}

// The lobe of `raw`, which keeps the rules of a lobe.
Lobe LobeOf(const RawLobe& raw) {
  const auto kappa = static_cast<double>(raw.kappa);
  return {
      .mean = base::math::Directionf<World>::FromUnit(VectorOf(raw.direction)),
      .weight = density::Probability(raw.weight),
      .kappa = raw.kappa,
      .peak =
          density::SolidAngleDensity<World>(static_cast<float>(PeakOf(kappa))),
      .spread = static_cast<float>(-std::expm1(-2 * kappa)),
      .distance = base::quantity::Meters<float>(raw.distance),
  };
}

// The lobes of `bytes`, once each keeps the rules of a lobe whose κ may be at
// most `max_kappa`.
std::expected<std::vector<Lobe>, Error> LobesOf(
    std::span<const std::byte> bytes, const RawHeader& header,
    float max_kappa) {
  std::vector<Lobe> lobes;
  lobes.reserve(header.lobe_count);
  for (std::uint32_t k = 0; k < header.lobe_count; ++k) {
    const auto raw = ElementAt<RawLobe>(bytes, header.lobes_offset, k);
    if (const std::string broken = BrokenRuleOf(raw, max_kappa);
        !broken.empty()) {
      return Broken(std::format("lobe {}: {}", k, broken));
    }
    lobes.push_back(LobeOf(raw));
  }
  return lobes;
}

// The neighbours of `bytes`, once each has a finite position and names a
// region of the array.
std::expected<std::vector<Neighbour>, Error> NeighboursOf(
    std::span<const std::byte> bytes, const RawHeader& header) {
  std::vector<Neighbour> neighbours;
  neighbours.reserve(header.neighbour_count);
  for (std::uint32_t i = 0; i < header.neighbour_count; ++i) {
    const auto raw =
        ElementAt<RawNeighbour>(bytes, header.neighbours_offset, i);
    const base::math::Pointf<World> position = PointOf(raw.position);
    if (!base::math::IsFinite(position)) {
      return Broken(std::format("neighbour {}: its position is not finite", i));
    }
    if (raw.region >= header.region_count) {
      return Broken(std::format("neighbour {}: its region {} is not one of {}",
                                i, raw.region, header.region_count));
    }
    neighbours.push_back(
        {.position = position, .region = RegionIndex(raw.region)});
  }
  return neighbours;
}

// Why `raw` breaks a rule of a region, of a field whose header is `header`,
// or empty when it keeps them.
std::string BrokenRuleOf(const RawRegion& raw, const RawHeader& header) {
  if (!base::math::IsFinite(PointOf(raw.pivot))) {
    return "its pivot is not finite";
  }
  if (raw.lobe_count > kMostLobes.Value() ||
      !IsWithin(raw.first_lobe, raw.lobe_count, header.lobe_count)) {
    return std::format("its {} lobes from {} are not of the array's {}",
                       raw.lobe_count, raw.first_lobe, header.lobe_count);
  }
  const bool reads_nearest =
      header.lookup == static_cast<std::uint32_t>(Lookup::kNearest);
  if (raw.neighbour_count > kMostNeighbours.Value() ||
      (reads_nearest && raw.neighbour_count == 0) ||
      !IsWithin(raw.first_neighbour, raw.neighbour_count,
                header.neighbour_count)) {
    return std::format("its {} neighbours from {} are not of the array's {}",
                       raw.neighbour_count, raw.first_neighbour,
                       header.neighbour_count);
  }
  return {};
}

// Divides the weights of `lobes`, the lobes of one region, by their sum, so
// that they add up to 1. Returns whether they weigh anything: a region whose
// lobes all weigh 0 says nothing, and keeps no lobes.
bool HasWeightsOfOne(std::span<Lobe> lobes) {
  double weights = 0;
  for (const Lobe& lobe : lobes) {
    weights += static_cast<double>(lobe.weight.Value());
  }
  if (!(weights > 0)) {
    return false;
  }
  for (Lobe& lobe : lobes) {
    lobe.weight = density::Probability(
        static_cast<float>(static_cast<double>(lobe.weight.Value()) / weights));
  }
  return true;
}

// The regions of `bytes`, once each keeps the rules of a region. The weights
// of each region's lobes, in `lobes`, become ones that add up to 1.
std::expected<std::vector<Region>, Error> RegionsOf(
    std::span<const std::byte> bytes, const RawHeader& header,
    std::span<Lobe> lobes) {
  std::vector<Region> regions;
  regions.reserve(header.region_count);
  for (std::uint32_t k = 0; k < header.region_count; ++k) {
    const auto raw = ElementAt<RawRegion>(bytes, header.regions_offset, k);
    if (const std::string broken = BrokenRuleOf(raw, header); !broken.empty()) {
      return Broken(std::format("region {}: {}", k, broken));
    }
    const bool weighs =
        HasWeightsOfOne(lobes.subspan(raw.first_lobe, raw.lobe_count));
    regions.push_back({
        .pivot = PointOf(raw.pivot),
        .first_lobe = LobeIndex(raw.first_lobe),
        .lobe_count = LobeCount(weighs ? raw.lobe_count : 0),
        .first_neighbour = NeighbourIndex(raw.first_neighbour),
        .neighbour_count = NeighbourCount(raw.neighbour_count),
    });
  }
  return regions;
}

// Why `node`, the node `place` of a tree of `header`, breaks a rule of a node,
// or empty when it keeps them.
std::string BrokenRuleOf(const Node& node, NodeIndex place,
                         const RawHeader& header) {
  if (node.cut() == Cut::kLeaf) {
    return node.region().Value() < header.region_count
               ? std::string()
               : std::format("its region {} is not one of {}",
                             node.region().Value(), header.region_count);
  }
  if (!base::math::IsFinite(node.split())) {
    return "its position is not finite";
  }
  const std::uint32_t first = node.first_child().Value();
  if (first <= place.Value() || first >= header.node_count - 1) {
    return std::format("its children {} and {} do not lie after it, among {}",
                       first, std::uint64_t{first} + 1, header.node_count);
  }
  return {};
}

// The nodes of `bytes`, once each keeps the rules of a node.
std::expected<std::vector<Node>, Error> NodesOf(
    std::span<const std::byte> bytes, const RawHeader& header) {
  std::vector<Node> nodes;
  nodes.reserve(header.node_count);
  for (std::uint32_t k = 0; k < header.node_count; ++k) {
    const auto raw = ElementAt<RawNode>(bytes, header.nodes_offset, k);
    const Node node(raw.split, raw.bits);
    if (const std::string broken = BrokenRuleOf(node, NodeIndex(k), header);
        !broken.empty()) {
      return Broken(std::format("node {}: {}", k, broken));
    }
    nodes.push_back(node);
  }
  return nodes;
}

}  // namespace

std::expected<FieldArrays, Error> FieldArrays::Read(
    std::span<const std::byte> bytes, float max_kappa) {
  const auto header = HeaderOf(bytes);
  if (!header.has_value()) {
    return std::unexpected(header.error());
  }
  FieldArrays arrays;
  auto lobes = LobesOf(bytes, *header, max_kappa);
  auto neighbours = NeighboursOf(bytes, *header);
  if (!lobes.has_value() || !neighbours.has_value()) {
    return std::unexpected(!lobes.has_value() ? lobes.error()
                                              : neighbours.error());
  }
  auto regions = RegionsOf(bytes, *header, *lobes);
  auto nodes = NodesOf(bytes, *header);
  if (!regions.has_value() || !nodes.has_value()) {
    return std::unexpected(!regions.has_value() ? regions.error()
                                                : nodes.error());
  }
  arrays.bounds_ = {PointOf(header->lower), PointOf(header->upper)};
  arrays.nodes_ = std::move(*nodes);
  arrays.regions_ = std::move(*regions);
  arrays.neighbours_ = std::move(*neighbours);
  arrays.lobes_ = std::move(*lobes);
  arrays.lookup_ = static_cast<Lookup>(header->lookup);
  arrays.parallax_ = static_cast<Parallax>(header->parallax);
  return arrays;
}

GuidingField FieldArrays::View() const {
  return {
      .bounds = bounds_,
      .nodes = nodes_,
      .regions = regions_,
      .neighbours = neighbours_,
      .lobes = lobes_,
      .lookup = lookup_,
      .parallax = parallax_,
  };
}

}  // namespace umbra::render::backend::guiding
