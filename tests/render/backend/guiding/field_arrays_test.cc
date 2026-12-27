// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks how FieldArrays reads the bytes of a guiding field
// (include/umbra/render/backend/guiding/field_arrays.h). The tests check that:
// - the bytes of a field that Open PGL trained are read;
// - bytes that break each rule of the file's description are refused with
//   kInvalidArgument, which names what is broken;
// - the view holds what the bytes say.
//
// The broken bytes start from a field of the tests' own, whose numbers the
// tests then change one at a time, through Open PGL's header of the layout.

#include "umbra/render/backend/guiding/field_arrays.h"

#include <gtest/gtest.h>
#include <openpgl/surfacefieldexport.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <string>
#include <vector>

#include "field_bytes.h"
#include "training_samples.h"
#include "umbra/base/bridge/openpgl/field.h"
#include "umbra/base/core/error.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/render/backend/guiding/field_layout.h"
#include "umbra/render/backend/guiding/guiding_field.h"

namespace umbra::render::backend::guiding {
namespace {

using ::umbra::base::core::ErrorCode;
using ::umbra::base::math::Pointf;
using ::umbra::base::math::World;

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
      {"weights that add up to 1.25",
       [](auto& bytes) {
         ChangeLobe(bytes, 0, [](auto& lobe) { lobe.weight = 0.5F; });
       },
       "region 0: its lobes' weights add up to 1.25"},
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
  };
}

// The bytes of a field that Open PGL trained are read, and the view holds as
// many elements as their header says.
TEST(FieldArraysTest, ReadsAFieldThatOpenPglTrained) {
  auto field = base::bridge::openpgl::Field::Create(
      {Pointf<World>(0, 0, 0), Pointf<World>(10, 3, 10)});
  ASSERT_TRUE(field.has_value()) << field.error().message();
  ASSERT_TRUE(field->Train(testing::RoomWithAWindow(100'000, 1)).has_value());
  const auto bytes = field->Export();
  ASSERT_TRUE(bytes.has_value()) << bytes.error().message();

  const auto arrays = FieldArrays::Read(*bytes);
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
  const auto arrays = FieldArrays::Read(TwoRegions());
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
  const auto arrays = FieldArrays::Read(bytes);
  ASSERT_FALSE(arrays.has_value());
  EXPECT_EQ(arrays.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_NE(arrays.error().message().find("40 bytes hold no header"),
            std::string::npos);
}

// Bytes that break a rule are refused with kInvalidArgument, which names the
// first number that breaks one. Each case breaks TwoRegions in one way.
TEST(FieldArraysTest, RefusesBytesThatBreakARule) {
  ASSERT_TRUE(FieldArrays::Read(TwoRegions()).has_value());
  std::vector<Breakage> breakages = HeaderAndTreeBreakages();
  for (std::vector<Breakage> more : {RegionBreakages(), LobeBreakages()}) {
    breakages.insert(breakages.end(), more.begin(), more.end());
  }
  for (const Breakage& breakage : breakages) {
    std::vector<std::byte> bytes = TwoRegions();
    breakage.breaks(bytes);
    const auto arrays = FieldArrays::Read(bytes);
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
  const auto arrays = FieldArrays::Read(testing::OneRegionField(region));
  ASSERT_FALSE(arrays.has_value());
  EXPECT_NE(arrays.error().message().find("region 0: its 33 lobes"),
            std::string::npos)
      << arrays.error().message();
}

}  // namespace
}  // namespace umbra::render::backend::guiding
