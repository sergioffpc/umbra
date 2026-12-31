// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the list of prims that a device's estimate fills in
// (include/umbra/device/pipeline/memory_estimate.h). They check that:
//
// - each prim of a whole change set is listed once, in the kinds' order, with
//   its path, the count of its instances and the triangles of a prototype;
// - a texture that two materials and a dome read is listed once, with the
//   three of them as its users, and a material with the prototype that binds
//   it;
// - a change set that updates or removes a prim, or names an id past its
//   kind's count, is refused;
// - the estimate by kind sums the prims and the bytes of no prim.

#include "umbra/device/pipeline/memory_estimate.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "estimated_scene.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/shared/metric/byte_range.h"
#include "umbra/shared/metric/commit_figures.h"
#include "umbra/shared/metric/frame_counts.h"
#include "umbra/shared/prim/change_set.h"
#include "umbra/shared/prim/render_data.h"

namespace umbra::device::pipeline {
namespace {

using ::testing::ElementsAre;

// The paths of `prims`, in their order.
std::vector<std::string> PathsOf(const std::vector<PrimEstimate>& prims) {
  std::vector<std::string> paths;
  for (const PrimEstimate& prim : prims) {
    paths.push_back(prim.path);
  }
  return paths;
}

// Every prim comes once: the prototypes, the lights, the materials, the
// camera, then the texture, named by its file. The rock is shown three
// times, and each light once.
TEST(ListPrimsTest, ListsEachPrimOnceInTheKindsOrder) {
  const testing::EstimatedScene scene;

  const auto estimate = ListPrims(scene.changes());

  ASSERT_TRUE(estimate.has_value()) << estimate.error().message();
  EXPECT_THAT(
      PathsOf(estimate->prims),
      ElementsAre("/World/Ground", "/World/Rock", "/World/Lamp", "/World/Sky",
                  "/World/Looks/Ground", "/World/Looks/Rock", "/World/Camera",
                  "/tex/noise.exr"));
  EXPECT_EQ(estimate->prims.at(1).prim, PrimKey(shared::prim::PrototypeId{1}));
  EXPECT_EQ(estimate->prims.at(1).instances, shared::prim::InstanceCount(3));
  EXPECT_EQ(estimate->prims.at(2).instances, shared::prim::InstanceCount(1));
  EXPECT_EQ(estimate->prims.at(4).instances, shared::prim::InstanceCount());
  EXPECT_EQ(
      estimate->prims.at(0).triangles,
      shared::metric::TriangleCount(testing::EstimatedScene::kGroundTriangles));
  EXPECT_FALSE(estimate->prims.at(4).triangles.has_value());
  EXPECT_EQ(estimate->ByKind(), shared::metric::RangeByKind());
  EXPECT_FALSE(estimate->capacity.has_value());
}

// The texture is one entry, with both materials and the dome that read it.
// Each material has the prototype that binds it, and the prototypes, the
// lamp and the camera have no user.
TEST(ListPrimsTest, NamesTheUsersOfEachSharedPrim) {
  const testing::EstimatedScene scene;

  const auto estimate = ListPrims(scene.changes());

  ASSERT_TRUE(estimate.has_value()) << estimate.error().message();
  const std::vector<PrimEstimate>& prims = estimate->prims;
  EXPECT_THAT(prims.back().users,
              ElementsAre(PrimKey(shared::prim::MaterialId{0}),
                          PrimKey(shared::prim::MaterialId{1}),
                          PrimKey(shared::prim::LightId{1})));
  EXPECT_THAT(prims.at(4).users,
              ElementsAre(PrimKey(shared::prim::PrototypeId{0})));
  EXPECT_THAT(prims.at(5).users,
              ElementsAre(PrimKey(shared::prim::PrototypeId{1})));
  for (const std::size_t unused : {0U, 1U, 2U, 3U, 6U}) {
    EXPECT_TRUE(prims.at(unused).users.empty()) << prims.at(unused).path;
  }
}

// A portal is used by the dome it lights.
TEST(ListPrimsTest, NamesTheDomesOfAPortal) {
  const std::array<shared::prim::LightId, 1> portals = {
      shared::prim::LightId{1}};
  std::array<shared::prim::Light, 2> lights{};
  lights.at(0).id = shared::prim::LightId{0};
  lights.at(0).path = "/World/Sky";
  lights.at(0).shape = shared::prim::Light::Dome{
      .texture = std::nullopt,
      .format = shared::prim::DomeTextureFormat::kAutomatic,
      .orientation = {},
      .portals = portals,
  };
  lights.at(1).id = shared::prim::LightId{1};
  lights.at(1).path = "/World/Window";
  lights.at(1).shape = shared::prim::Light::Portal{};
  shared::prim::ChangeSet changes;
  changes.ids.lights = shared::prim::IdCount<shared::prim::LightId>(2);
  changes.lights.added = lights;

  const auto estimate = ListPrims(changes);

  ASSERT_TRUE(estimate.has_value()) << estimate.error().message();
  EXPECT_THAT(estimate->prims.at(1).users,
              ElementsAre(PrimKey(shared::prim::LightId{0})));
}

// An estimate is of a whole frame: a change set that removes or updates a
// prim is refused, and so is an id at its kind's count.
TEST(ListPrimsTest, RefusesAChangeSetThatIsNotWhole) {
  const testing::EstimatedScene scene;
  const std::array<shared::prim::MaterialId, 1> removed = {
      shared::prim::MaterialId{0}};
  shared::prim::ChangeSet removes = scene.changes();
  removes.materials.removed = removed;
  shared::prim::ChangeSet past = scene.changes();
  past.ids.textures = shared::prim::IdCount<shared::prim::TextureId>(0);

  for (const shared::prim::ChangeSet& changes : {removes, past}) {
    const auto estimate = ListPrims(changes);
    ASSERT_FALSE(estimate.has_value());
    EXPECT_EQ(estimate.error().code(), base::core::ErrorCode::kInvalidArgument);
  }
}

// The bytes by kind are those of every prim, and those of no prim.
TEST(MemoryEstimateTest, SumsThePrimsAndTheBytesOfNoPrim) {
  using enum shared::metric::MemoryKind;
  MemoryEstimate estimate;
  estimate.prims.resize(2);
  estimate.prims.at(0).bytes.at(kPoints) =
      shared::metric::ByteRange::Exactly(base::quantity::Bytes(100));
  estimate.prims.at(1).bytes.at(kPoints) = {
      .minimum = base::quantity::Bytes(10),
      .maximum = base::quantity::Bytes(30)};
  estimate.unowned.at(kFilms) =
      shared::metric::ByteRange::Exactly(base::quantity::Bytes(7));

  const shared::metric::RangeByKind kinds = estimate.ByKind();

  EXPECT_EQ(kinds.at(kPoints),
            (shared::metric::ByteRange{.minimum = base::quantity::Bytes(110),
                                       .maximum = base::quantity::Bytes(130)}));
  EXPECT_EQ(kinds.at(kFilms),
            shared::metric::ByteRange::Exactly(base::quantity::Bytes(7)));
  EXPECT_EQ(kinds.total(),
            (shared::metric::ByteRange{.minimum = base::quantity::Bytes(117),
                                       .maximum = base::quantity::Bytes(137)}));
}

}  // namespace
}  // namespace umbra::device::pipeline
