// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks how FieldArrays reads the bytes of a guiding field
// (include/umbra/render/backend/guiding/field_arrays.h). The tests check that:
// - the bytes of a field that Open PGL trained are read, even where its lobes
//   are as narrow as Open PGL makes them;
// - distances of 0 and of infinity are read;
// - bytes that break each rule of the file's description are refused with
//   kInvalidArgument, which names what is broken;
// - the view holds what the bytes say.
//
// The broken bytes start from a field of the tests' own, whose numbers the
// tests then change one at a time, through Open PGL's header of the layout.

#include "umbra/render/backend/guiding/field_arrays.h"

#include <gtest/gtest.h>
#include <openpgl/common.h>
#include <openpgl/surfacefieldexport.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "exported_layout.h"
#include "field_bytes.h"
#include "training_samples.h"
#include "umbra/base/bridge/openpgl/field.h"
#include "umbra/base/core/error.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/guiding/field_layout.h"
#include "umbra/render/backend/guiding/guiding_field.h"

namespace umbra::render::backend::guiding {
namespace {

namespace openpgl = ::umbra::base::bridge::openpgl;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::math::Pointf;
using ::umbra::base::math::World;

// The reader's copy of Open PGL's layout (exported_layout.h, field_layout.h)
// matches Open PGL's header: each struct's size and the place of each of its
// numbers, and the numbers of the lookups and of the most lobes. A change of
// Open PGL's layout fails here, as the tests build. The checks stand in a test
// because the render backend may not include Open PGL's header, which the
// bridge owns, and the bridge may not include the render backend's.

// Whether T has the size of Open PGL's U.
template <typename T, typename U>
constexpr bool kSameSize = sizeof(T) == sizeof(U);

static_assert(kSameSize<guiding_internal::RawHeader, PGLSurfaceFieldHeader>);
static_assert(offsetof(guiding_internal::RawHeader, size) ==
              offsetof(PGLSurfaceFieldHeader, size));
static_assert(offsetof(guiding_internal::RawHeader, nodes_offset) ==
              offsetof(PGLSurfaceFieldHeader, nodesOffset));
static_assert(offsetof(guiding_internal::RawHeader, regions_offset) ==
              offsetof(PGLSurfaceFieldHeader, regionsOffset));
static_assert(offsetof(guiding_internal::RawHeader, neighbours_offset) ==
              offsetof(PGLSurfaceFieldHeader, neighboursOffset));
static_assert(offsetof(guiding_internal::RawHeader, lobes_offset) ==
              offsetof(PGLSurfaceFieldHeader, lobesOffset));
static_assert(offsetof(guiding_internal::RawHeader, node_count) ==
              offsetof(PGLSurfaceFieldHeader, numNodes));
static_assert(offsetof(guiding_internal::RawHeader, region_count) ==
              offsetof(PGLSurfaceFieldHeader, numRegions));
static_assert(offsetof(guiding_internal::RawHeader, neighbour_count) ==
              offsetof(PGLSurfaceFieldHeader, numNeighbours));
static_assert(offsetof(guiding_internal::RawHeader, lobe_count) ==
              offsetof(PGLSurfaceFieldHeader, numLobes));
static_assert(offsetof(guiding_internal::RawHeader, lookup) ==
              offsetof(PGLSurfaceFieldHeader, lookup));
static_assert(offsetof(guiding_internal::RawHeader, parallax) ==
              offsetof(PGLSurfaceFieldHeader, parallax));
static_assert(offsetof(guiding_internal::RawHeader, lower) ==
              offsetof(PGLSurfaceFieldHeader, boundsLower));
static_assert(offsetof(guiding_internal::RawHeader, upper) ==
              offsetof(PGLSurfaceFieldHeader, boundsUpper));

static_assert(kSameSize<guiding_internal::RawNode, PGLSurfaceFieldNode>);
static_assert(kSameSize<Node, PGLSurfaceFieldNode>);
static_assert(offsetof(guiding_internal::RawNode, split) ==
              offsetof(PGLSurfaceFieldNode, splitPosition));
static_assert(offsetof(guiding_internal::RawNode, bits) ==
              offsetof(PGLSurfaceFieldNode, axisAndIndex));

static_assert(kSameSize<guiding_internal::RawRegion, PGLSurfaceFieldRegion>);
static_assert(kSameSize<Region, PGLSurfaceFieldRegion>);
static_assert(offsetof(guiding_internal::RawRegion, pivot) ==
              offsetof(PGLSurfaceFieldRegion, pivot));
static_assert(offsetof(guiding_internal::RawRegion, first_lobe) ==
              offsetof(PGLSurfaceFieldRegion, firstLobe));
static_assert(offsetof(guiding_internal::RawRegion, lobe_count) ==
              offsetof(PGLSurfaceFieldRegion, numLobes));
static_assert(offsetof(guiding_internal::RawRegion, first_neighbour) ==
              offsetof(PGLSurfaceFieldRegion, firstNeighbour));
static_assert(offsetof(guiding_internal::RawRegion, neighbour_count) ==
              offsetof(PGLSurfaceFieldRegion, numNeighbours));

static_assert(
    kSameSize<guiding_internal::RawNeighbour, PGLSurfaceFieldNeighbour>);
static_assert(kSameSize<Neighbour, PGLSurfaceFieldNeighbour>);
static_assert(offsetof(guiding_internal::RawNeighbour, position) ==
              offsetof(PGLSurfaceFieldNeighbour, position));
static_assert(offsetof(guiding_internal::RawNeighbour, region) ==
              offsetof(PGLSurfaceFieldNeighbour, region));

static_assert(kSameSize<guiding_internal::RawLobe, PGLSurfaceFieldLobe>);
static_assert(kSameSize<Lobe, PGLSurfaceFieldLobe>);
static_assert(offsetof(guiding_internal::RawLobe, direction) ==
              offsetof(PGLSurfaceFieldLobe, direction));
static_assert(offsetof(guiding_internal::RawLobe, weight) ==
              offsetof(PGLSurfaceFieldLobe, weight));
static_assert(offsetof(guiding_internal::RawLobe, kappa) ==
              offsetof(PGLSurfaceFieldLobe, kappa));
static_assert(offsetof(guiding_internal::RawLobe, normalization) ==
              offsetof(PGLSurfaceFieldLobe, normalization));
static_assert(offsetof(guiding_internal::RawLobe, e_minus_2_kappa) ==
              offsetof(PGLSurfaceFieldLobe, eMinus2Kappa));
static_assert(offsetof(guiding_internal::RawLobe, distance) ==
              offsetof(PGLSurfaceFieldLobe, distance));

static_assert(std::to_underlying(Lookup::kRegion) ==
              PGL_SURFACE_FIELD_LOOKUP_REGION);
static_assert(std::to_underlying(Lookup::kNearest) ==
              PGL_SURFACE_FIELD_LOOKUP_NEAREST);
static_assert(kMostLobes.Value() == PGL_VMM_MAX_COMPONENTS);

constexpr float kNan = std::numeric_limits<float>::quiet_NaN();

// A field of two regions, cut at x = 0, which reads the nearest regions and
// turns its lobes. Region 0 has two lobes, and region 1 one.
std::vector<std::byte> TwoRegions() {
  return testing::FieldOf(
      {testing::CutAt(0, 0, 1), testing::Leaf(0), testing::Leaf(1)},
      {{.pivot = {-0.5F, 0, 0},
        .lobes = {{.direction = {1, 0, 0}, .weight = 0.25F, .kappa = 10},
                  {.direction = {0, 1, 0},
                   .weight = 0.75F,
                   .kappa = 0,
                   .distance = 2}}},
       {.pivot = {0.5F, 0, 0},
        .lobes = {{.direction = {0, 0, 1}, .weight = 1, .kappa = 1'000}}}},
      PGL_SURFACE_FIELD_LOOKUP_NEAREST, 1);
}

// `count` samples at points of a box of 10 m × 3 m × 10 m, each of which
// sees a point light at (5, 100, 5), and nothing else. The lobes that Open PGL
// trains on them are as narrow as it makes any.
std::vector<openpgl::Sample> TowardAPointLight(std::size_t count,
                                               unsigned seed) {
  std::mt19937 generator(seed);
  std::uniform_real_distribution<float> uniform(0, 1);
  std::vector<openpgl::Sample> samples;
  samples.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    const Pointf<World> position(10 * uniform(generator),
                                 3 * uniform(generator),
                                 10 * uniform(generator));
    const base::math::Normalization<World, float> toward(
        Pointf<World>(5, 100, 5) - position);
    samples.push_back({
        .position = position,
        .direction = toward.direction,
        .light = 1'000,
        .density = 0.2F,
        .distance = base::quantity::Meters<float>(toward.length),
    });
  }
  return samples;
}

// The header of `bytes`.
PGLSurfaceFieldHeader HeaderOf(const std::vector<std::byte>& bytes) {
  return testing::Get<PGLSurfaceFieldHeader>(bytes, 0);
}

// Changes the element `index` of type T of the array at `offset` of `bytes`
// by `change`.
template <typename T>
void Change(std::vector<std::byte>& bytes, std::uint64_t offset,
            std::uint64_t index, const std::function<void(T&)>& change) {
  const std::uint64_t at = offset + (index * sizeof(T));
  T element = testing::Get<T>(bytes, at);
  change(element);
  testing::Put(bytes, at, element);
}

// Changes the header of `bytes` by `change`.
void ChangeHeader(std::vector<std::byte>& bytes,
                  const std::function<void(PGLSurfaceFieldHeader&)>& change) {
  Change<PGLSurfaceFieldHeader>(bytes, 0, 0, change);
}

// Changes node `index` of `bytes` by `change`.
void ChangeNode(std::vector<std::byte>& bytes, std::uint64_t index,
                const std::function<void(PGLSurfaceFieldNode&)>& change) {
  Change<PGLSurfaceFieldNode>(bytes, HeaderOf(bytes).nodesOffset, index,
                              change);
}

// Changes region `index` of `bytes` by `change`.
void ChangeRegion(std::vector<std::byte>& bytes, std::uint64_t index,
                  const std::function<void(PGLSurfaceFieldRegion&)>& change) {
  Change<PGLSurfaceFieldRegion>(bytes, HeaderOf(bytes).regionsOffset, index,
                                change);
}

// Changes neighbour `index` of `bytes` by `change`.
void ChangeNeighbour(
    std::vector<std::byte>& bytes, std::uint64_t index,
    const std::function<void(PGLSurfaceFieldNeighbour&)>& change) {
  Change<PGLSurfaceFieldNeighbour>(bytes, HeaderOf(bytes).neighboursOffset,
                                   index, change);
}

// Changes lobe `index` of `bytes` by `change`.
void ChangeLobe(std::vector<std::byte>& bytes, std::uint64_t index,
                const std::function<void(PGLSurfaceFieldLobe&)>& change) {
  Change<PGLSurfaceFieldLobe>(bytes, HeaderOf(bytes).lobesOffset, index,
                              change);
}

// A way to break the bytes of TwoRegions, and what the error then names.
struct Breakage {
  // What it breaks, for a failure's message.
  std::string what;
  // Breaks the bytes.
  std::function<void(std::vector<std::byte>&)> breaks;
  // A part of the error's message.
  std::string named;
};

// The ways to break the header and the tree.
std::vector<Breakage> HeaderAndTreeBreakages() {
  return {
      {"a byte too many", [](auto& bytes) { bytes.emplace_back(); },
       "the header says"},
      {"nodes over the header",
       [](auto& bytes) {
         ChangeHeader(bytes, [](auto& header) { header.nodesOffset = 0; });
       },
       "the nodes do not lie after the header"},
      {"a lobe past the end",
       [](auto& bytes) {
         ChangeHeader(bytes, [](auto& header) { ++header.numLobes; });
       },
       "the lobes do not lie"},
      {"the weighted lookup",
       [](auto& bytes) {
         ChangeHeader(bytes, [](auto& header) { header.lookup = 2; });
       },
       "lookup 2"},
      {"a parallax of 2",
       [](auto& bytes) {
         ChangeHeader(bytes, [](auto& header) { header.parallax = 2; });
       },
       "parallax 2"},
      {"a box with a NaN",
       [](auto& bytes) {
         ChangeHeader(bytes,
                      [](auto& header) { header.boundsUpper[1] = kNan; });
       },
       "its box"},
      {"a box inside out",
       [](auto& bytes) {
         ChangeHeader(bytes, [](auto& header) { header.boundsLower[2] = 2; });
       },
       "its box"},
      {"no node",
       [](auto& bytes) {
         ChangeHeader(bytes, [](auto& header) { header.numNodes = 0; });
       },
       "no node"},
      {"a node that leads to itself",
       [](auto& bytes) {
         ChangeNode(bytes, 0,
                    [](auto& node) { node = testing::CutAt(1, 0, 0); });
       },
       "node 0: its children 0 and 1"},
      {"a node whose second child is past the end",
       [](auto& bytes) {
         ChangeNode(bytes, 0,
                    [](auto& node) { node = testing::CutAt(1, 0, 2); });
       },
       "node 0: its children 2 and 3"},
      {"a cut at a NaN",
       [](auto& bytes) {
         ChangeNode(bytes, 0, [](auto& node) { node.splitPosition = kNan; });
       },
       "node 0: its position"},
      {"a leaf of no region",
       [](auto& bytes) {
         ChangeNode(bytes, 2, [](auto& node) { node = testing::Leaf(2); });
       },
       "node 2: its region 2"},
  };
}

// The ways to break the regions and the neighbours.
std::vector<Breakage> RegionBreakages() {
  return {
      {"a pivot with a NaN",
       [](auto& bytes) {
         ChangeRegion(bytes, 0, [](auto& region) { region.pivot[0] = kNan; });
       },
       "region 0: its pivot"},
      {"lobes past the array",
       [](auto& bytes) {
         ChangeRegion(bytes, 1, [](auto& region) {
           region.firstLobe = 2;
           region.numLobes = 2;
         });
       },
       "region 1: its 2 lobes from 2"},
      {"no neighbour, read by the nearest",
       [](auto& bytes) {
         ChangeRegion(bytes, 1, [](auto& region) { region.numNeighbours = 0; });
       },
       "region 1: its 0 neighbours"},
      {"neighbours past the array",
       [](auto& bytes) {
         ChangeRegion(bytes, 1,
                      [](auto& region) { region.firstNeighbour = 3; });
       },
       "region 1: its 2 neighbours from 3"},
      {"a neighbour of no region",
       [](auto& bytes) {
         ChangeNeighbour(bytes, 3,
                         [](auto& neighbour) { neighbour.region = 2; });
       },
       "neighbour 3: its region 2"},
      {"a neighbour at a NaN",
       [](auto& bytes) {
         ChangeNeighbour(bytes, 1,
                         [](auto& neighbour) { neighbour.position[2] = kNan; });
       },
       "neighbour 1: its position"},
  };
}

// The ways to break the lobes.
std::vector<Breakage> LobeBreakages() {
  return {
      {"a mean of length 2",
       [](auto& bytes) {
         ChangeLobe(bytes, 2, [](auto& lobe) { lobe.direction[2] = 2; });
       },
       "lobe 2: its mean"},
      {"a weight of 1.5",
       [](auto& bytes) {
         ChangeLobe(bytes, 2, [](auto& lobe) { lobe.weight = 1.5F; });
       },
       "lobe 2: its weight"},
      {"a kappa below 0",
       [](auto& bytes) {
         ChangeLobe(bytes, 2, [](auto& lobe) { lobe.kappa = -1; });
       },
       "lobe 2: its kappa"},
      {"a kappa of NaN",
       [](auto& bytes) {
         ChangeLobe(bytes, 2, [](auto& lobe) { lobe.kappa = kNan; });
       },
       "lobe 2: its kappa"},
      {"a normalization that is not its kappa's",
       [](auto& bytes) {
         ChangeLobe(bytes, 0, [](auto& lobe) { lobe.normalization *= 1.01F; });
       },
       "lobe 0: its normalization"},
      {"an e^(-2 kappa) that is not its kappa's",
       [](auto& bytes) {
         ChangeLobe(bytes, 0, [](auto& lobe) { lobe.eMinus2Kappa = 0.5F; });
       },
       "lobe 0: its e^(-2 kappa)"},
      {"a distance of NaN",
       [](auto& bytes) {
         ChangeLobe(bytes, 1, [](auto& lobe) { lobe.distance = kNan; });
       },
       "lobe 1: its distance"},
      {"a kappa of twice the bridge's limit",
       [](auto& bytes) {
         ChangeLobe(bytes, 2,
                    [](auto& lobe) { lobe.kappa = 2 * openpgl::kKappaLimit; });
       },
       "lobe 2: its kappa 640000 is above"},
      {"a distance below 0",
       [](auto& bytes) {
         ChangeLobe(bytes, 1, [](auto& lobe) { lobe.distance = -2; });
       },
       "lobe 1: its distance -2 is below 0"},
      {"a distance of minus infinity",
       [](auto& bytes) {
         ChangeLobe(bytes, 1, [](auto& lobe) {
           lobe.distance = -std::numeric_limits<float>::infinity();
         });
       },
       "lobe 1: its distance -inf is below 0"},
  };
}

// The bytes of a field that Open PGL trained are read, and the view holds as
// many elements as their header says.
TEST(FieldArraysTest, ReadsAFieldThatOpenPglTrained) {
  auto field = openpgl::Field::Create(
      {Pointf<World>(0, 0, 0), Pointf<World>(10, 3, 10)});
  ASSERT_TRUE(field.has_value()) << field.error().message();
  ASSERT_TRUE(field->Train(testing::RoomWithAWindow(100'000, 1)).has_value());
  const auto bytes = field->Export();
  ASSERT_TRUE(bytes.has_value()) << bytes.error().message();

  const auto arrays = FieldArrays::Read(*bytes, openpgl::kLargestKappa);
  ASSERT_TRUE(arrays.has_value()) << arrays.error().message();
  const GuidingField view = arrays->View();
  const auto header = testing::Get<PGLSurfaceFieldHeader>(*bytes, 0);
  EXPECT_EQ(view.nodes.size(), header.numNodes);
  EXPECT_EQ(view.regions.size(), header.numRegions);
  EXPECT_EQ(view.neighbours.size(), header.numNeighbours);
  EXPECT_EQ(view.lobes.size(), header.numLobes);
  EXPECT_EQ(view.lookup, Lookup::kNearest);
  EXPECT_EQ(view.parallax, Parallax::kTurned);
  EXPECT_GT(view.regions.size(), 1U);
}

// The view of TwoRegions holds its numbers: the box, the tree, the regions
// with their pivots and counts, the neighbours, and the lobes, whose peak and
// spread come from κ.
TEST(FieldArraysTest, ViewsWhatTheBytesSay) {
  const auto arrays = FieldArrays::Read(TwoRegions(), openpgl::kLargestKappa);
  ASSERT_TRUE(arrays.has_value()) << arrays.error().message();
  const GuidingField view = arrays->View();
  EXPECT_EQ(view.bounds.Min(), Pointf<World>(-1, -1, -1));
  EXPECT_EQ(view.bounds.Max(), Pointf<World>(1, 1, 1));
  ASSERT_EQ(view.nodes.size(), 3U);
  EXPECT_EQ(view.nodes.front().cut(), Cut::kX);
  EXPECT_EQ(view.nodes.front().first_child(), NodeIndex(1));
  EXPECT_EQ(view.nodes.back().cut(), Cut::kLeaf);
  EXPECT_EQ(view.nodes.back().region(), RegionIndex(1));
  ASSERT_EQ(view.regions.size(), 2U);
  EXPECT_EQ(view.regions.back().pivot, Pointf<World>(0.5F, 0, 0));
  EXPECT_EQ(view.regions.back().first_lobe, LobeIndex(2));
  EXPECT_EQ(view.regions.back().lobe_count, LobeCount(1));
  EXPECT_EQ(view.regions.back().first_neighbour, NeighbourIndex(2));
  EXPECT_EQ(view.regions.back().neighbour_count, NeighbourCount(2));
  ASSERT_EQ(view.neighbours.size(), 4U);
  EXPECT_EQ(view.neighbours.back().region, RegionIndex(0));
  ASSERT_EQ(view.lobes.size(), 3U);
  const Lobe& wide = view.lobes[1];
  EXPECT_EQ(wide.kappa, 0.0F);
  EXPECT_FLOAT_EQ(wide.peak.Value(), testing::kUniformDensity);
  EXPECT_EQ(wide.spread, 0.0F);
  EXPECT_EQ(wide.distance.Value(), 2.0F);
  const Lobe& narrow = view.lobes[2];
  EXPECT_FLOAT_EQ(narrow.peak.Value(),
                  1'000.0F / (2 * std::numbers::pi_v<float>));
  EXPECT_EQ(narrow.spread, 1.0F);
}

// Fewer bytes than a header hold are refused.
TEST(FieldArraysTest, RefusesBytesWithoutAHeader) {
  const std::vector<std::byte> bytes(40);
  const auto arrays = FieldArrays::Read(bytes, openpgl::kLargestKappa);
  ASSERT_FALSE(arrays.has_value());
  EXPECT_EQ(arrays.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_NE(arrays.error().message().find("40 bytes hold no header"),
            std::string::npos);
}

// Bytes that break a rule are refused with kInvalidArgument, which names the
// first number that breaks one. Each case breaks TwoRegions in one way.
TEST(FieldArraysTest, RefusesBytesThatBreakARule) {
  ASSERT_TRUE(
      FieldArrays::Read(TwoRegions(), openpgl::kLargestKappa).has_value());
  std::vector<Breakage> breakages = HeaderAndTreeBreakages();
  for (std::vector<Breakage> more : {RegionBreakages(), LobeBreakages()}) {
    breakages.insert(breakages.end(), more.begin(), more.end());
  }
  for (const Breakage& breakage : breakages) {
    std::vector<std::byte> bytes = TwoRegions();
    breakage.breaks(bytes);
    const auto arrays = FieldArrays::Read(bytes, openpgl::kLargestKappa);
    ASSERT_FALSE(arrays.has_value()) << breakage.what;
    EXPECT_EQ(arrays.error().code(), ErrorCode::kInvalidArgument)
        << breakage.what;
    EXPECT_NE(arrays.error().message().find(breakage.named), std::string::npos)
        << breakage.what << ": " << arrays.error().message();
  }
}

// A region of 33 lobes holds more than Open PGL's 32, and is refused.
TEST(FieldArraysTest, RefusesARegionOfMoreThan32Lobes) {
  testing::RegionSpec region;
  region.lobes.assign(33, {.weight = 1.0F / 33});
  const auto arrays = FieldArrays::Read(testing::OneRegionField(region),
                                        openpgl::kLargestKappa);
  ASSERT_FALSE(arrays.has_value());
  EXPECT_NE(arrays.error().message().find("region 0: its 33 lobes"),
            std::string::npos)
      << arrays.error().message();
}

// Open PGL holds a lobe's width as a float mean cosine, and stops it at the
// mean cosine of the limit that the bridge sets. The narrowest lobes that it
// trains toward a point light hold exactly the bridge's kLargestKappa, and none
// holds more. Read keeps them.
TEST(FieldArraysTest, ReadsTheNarrowestLobesThatOpenPglTrains) {
  auto field = openpgl::Field::Create(
      {Pointf<World>(0, 0, 0), Pointf<World>(10, 3, 10)});
  ASSERT_TRUE(field.has_value()) << field.error().message();
  for (unsigned seed = 1; seed <= 3; ++seed) {
    ASSERT_TRUE(field->Train(TowardAPointLight(200'000, seed)).has_value());
  }
  const auto bytes = field->Export();
  ASSERT_TRUE(bytes.has_value()) << bytes.error().message();

  const PGLSurfaceFieldHeader header = HeaderOf(*bytes);
  float narrowest = 0;
  for (std::uint64_t k = 0; k < header.numLobes; ++k) {
    const auto lobe = testing::Get<PGLSurfaceFieldLobe>(
        *bytes, header.lobesOffset + (k * sizeof(PGLSurfaceFieldLobe)));
    narrowest = std::max(narrowest, lobe.kappa);
  }
  EXPECT_EQ(narrowest, openpgl::kLargestKappa);
  const auto arrays = FieldArrays::Read(*bytes, openpgl::kLargestKappa);
  EXPECT_TRUE(arrays.has_value()) << arrays.error().message();
}

// A lobe wider than the maximum that Read is given is refused, and the error
// names both numbers.
TEST(FieldArraysTest, RefusesAKappaAboveTheMaximumItIsGiven) {
  const auto arrays = FieldArrays::Read(TwoRegions(), 500);
  ASSERT_FALSE(arrays.has_value());
  EXPECT_EQ(arrays.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_NE(arrays.error().message().find(
                "lobe 2: its kappa 1000 is above the maximum 500"),
            std::string::npos)
      << arrays.error().message();
}

// A lobe of the bridge's kLargestKappa, the κ that Open PGL writes for its
// narrowest lobes (see ReadsTheNarrowestLobesThatOpenPglTrains), is read, and
// one of the next float above it is refused.
TEST(FieldArraysTest, ReadsAKappaUpToTheLargestThatOpenPglWrites) {
  testing::RegionSpec region;
  region.lobes = {{.weight = 1, .kappa = openpgl::kLargestKappa}};
  const auto arrays = FieldArrays::Read(testing::OneRegionField(region),
                                        openpgl::kLargestKappa);
  ASSERT_TRUE(arrays.has_value()) << arrays.error().message();
  EXPECT_EQ(arrays->View().lobes.front().kappa, openpgl::kLargestKappa);

  region.lobes.front().kappa = std::nextafter(
      openpgl::kLargestKappa, std::numeric_limits<float>::infinity());
  const auto above = FieldArrays::Read(testing::OneRegionField(region),
                                       openpgl::kLargestKappa);
  ASSERT_FALSE(above.has_value());
  EXPECT_NE(above.error().message().find("lobe 0: its kappa"),
            std::string::npos)
      << above.error().message();
}

// A region whose lobes' weights do not add up to 1 is read with each weight
// divided by their sum, so that its densities add up to 1 over the sphere and
// its draws follow them. Open PGL writes such regions: in ALab, one whose
// weights add up to 0.406. Here region 0's two lobes weigh 0.25 and 0.156, and
// are read as 0.616 and 0.384.
TEST(FieldArraysTest, ReadsARegionWhoseWeightsDoNotAddUpTo1) {
  std::vector<std::byte> bytes = TwoRegions();
  ChangeLobe(bytes, 1, [](auto& lobe) { lobe.weight = 0.156F; });
  const auto arrays = FieldArrays::Read(bytes, openpgl::kLargestKappa);
  ASSERT_TRUE(arrays.has_value()) << arrays.error().message();
  const GuidingField view = arrays->View();
  EXPECT_NEAR(view.lobes[0].weight.Value(), 0.25 / 0.406, 1e-6);
  EXPECT_NEAR(view.lobes[1].weight.Value(), 0.156 / 0.406, 1e-6);
  EXPECT_EQ(view.lobes[2].weight.Value(), 1.0F);
}

// A region whose lobes all weigh 0 says nothing, and is read as a region
// without lobes, where the field has no answer.
TEST(FieldArraysTest, ReadsARegionWhoseLobesWeighNothingAsOneWithoutLobes) {
  std::vector<std::byte> bytes = TwoRegions();
  ChangeLobe(bytes, 2, [](auto& lobe) { lobe.weight = 0; });
  const auto arrays = FieldArrays::Read(bytes, openpgl::kLargestKappa);
  ASSERT_TRUE(arrays.has_value()) << arrays.error().message();
  EXPECT_EQ(arrays->View().regions[1].lobe_count, LobeCount());
}

// A distance of 0 and an infinite one are read: Open PGL writes 0 for a lobe
// whose distance it has not learned, and turns neither.
TEST(FieldArraysTest, ReadsDistancesOf0AndInfinity) {
  std::vector<std::byte> bytes = TwoRegions();
  ChangeLobe(bytes, 1, [](auto& lobe) { lobe.distance = 0; });
  ChangeLobe(bytes, 2, [](auto& lobe) {
    lobe.distance = std::numeric_limits<float>::infinity();
  });
  const auto arrays = FieldArrays::Read(bytes, openpgl::kLargestKappa);
  ASSERT_TRUE(arrays.has_value()) << arrays.error().message();
  EXPECT_EQ(arrays->View().lobes[1].distance.Value(), 0.0F);
  EXPECT_EQ(arrays->View().lobes[2].distance.Value(),
            std::numeric_limits<float>::infinity());
}

}  // namespace
}  // namespace umbra::render::backend::guiding
