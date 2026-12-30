// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the decision to keep, refit or rebuild a prototype's acceleration
// structure when the prototype changes. The structure is a tree of boxes around
// the prototype's triangles. A refit resizes the boxes, and a rebuild sorts the
// triangles into boxes afresh (include/umbra/device/memory/accel_update.h).
//
// A wrong decision has a price either way. A refit after the triangles changed
// leaves boxes around triangles that are gone, and the image is wrong. A
// rebuild where a refit would do costs time. So a device refits exactly when
// all of these hold:
//
// - The points changed, and the triangles did not.
// - The structure was built to be refitted.
// - The number of motion samples and of points is unchanged.
// - Fewer than kMaxRefits refits came before.
//
// The tests of PlanAccelUpdate break one of these at a time, and check the
// answer. One test breaks none.

#include "umbra/device/memory/accel_update.h"

#include <gtest/gtest.h>

#include <array>
#include <span>

#include "umbra/base/quantity/numbered.h"
#include "umbra/shared/prim/change_set.h"
#include "umbra/shared/prim/prototype.h"
#include "umbra/shared/prim/render_data.h"

namespace umbra::device::memory {
namespace {

// The points of a prototype that moves: two motion samples of three points.
constexpr AccelPoints kPoints{
    .motion_samples = base::quantity::MotionSampleCount(2),
    .count = shared::prim::PointCount(3),
};

// A refittable acceleration structure built from kPoints, and refitted
// `refits` times since.
HeldAccel RefittableAfter(RefitCount refits) {
  return {
      .kind = AccelKind::kRefittable,
      .points = kPoints,
      .refits = refits,
  };
}

// AccelPointsOf counts both numbers a refit needs unchanged. Two motion
// samples of three points give kPoints.
TEST(AccelPointsOfTest, CountsTheMotionSamplesAndThePointsOfEach) {
  const std::array<shared::prim::Float3, 3> first{};
  const std::array<shared::prim::Float3, 3> second{};
  const std::array<std::span<const shared::prim::Float3>, 2> samples = {first,
                                                                        second};
  shared::prim::Prototype prototype;
  prototype.points = samples;
  EXPECT_EQ(AccelPointsOf(prototype), kPoints);
}

// A prototype with no points counts no motion sample and no point.
TEST(AccelPointsOfTest, CountsNothingWithoutPoints) {
  EXPECT_EQ(AccelPointsOf(shared::prim::Prototype{}), AccelPoints{});
}

// An update that moves no point keeps the structure. The update here changes a
// primvar, a value given on the surface, and no box depends on it.
TEST(PlanAccelUpdateTest, KeepsItWhenNeitherTopologyNorPointsChange) {
  EXPECT_EQ(PlanAccelUpdate(RefittableAfter(RefitCount()),
                            shared::prim::ChangeFlags::kPrimvars, kPoints),
            AccelUpdate::kKeep);
}

// A topology change rebuilds, whatever else changed. New triangles come
// with new points, and the topology wins over the points.
TEST(PlanAccelUpdateTest, RebuildsItWhenTheTopologyChanges) {
  EXPECT_EQ(PlanAccelUpdate(RefittableAfter(RefitCount()),
                            shared::prim::ChangeFlags::kTopology |
                                shared::prim::ChangeFlags::kPoints,
                            kPoints),
            AccelUpdate::kRebuildTopology);
}

// A structure built for tracing alone cannot be refitted. When its points
// change, the device rebuilds it to be refitted.
TEST(PlanAccelUpdateTest, RebuildsAStaticOneToBeRefitted) {
  const HeldAccel held{
      .kind = AccelKind::kStatic,
      .points = kPoints,
      .refits = RefitCount(),
  };
  EXPECT_EQ(PlanAccelUpdate(held, shared::prim::ChangeFlags::kPoints, kPoints),
            AccelUpdate::kRebuildToRefit);
}

// A refittable structure whose points move is refitted. This holds from
// the first refit up to the last one kMaxRefits allows.
TEST(PlanAccelUpdateTest, RefitsARefittableOne) {
  EXPECT_EQ(PlanAccelUpdate(RefittableAfter(RefitCount()),
                            shared::prim::ChangeFlags::kPoints, kPoints),
            AccelUpdate::kRefit);
  EXPECT_EQ(PlanAccelUpdate(RefittableAfter(kMaxRefits - RefitCount(1)),
                            shared::prim::ChangeFlags::kPoints, kPoints),
            AccelUpdate::kRefit);
}

// A refit cannot follow a change in the number of motion samples. Two
// samples become one, and the device rebuilds.
TEST(PlanAccelUpdateTest, RebuildsItWhenTheMotionSamplesChange) {
  EXPECT_EQ(
      PlanAccelUpdate(RefittableAfter(RefitCount()),
                      shared::prim::ChangeFlags::kPoints,
                      {.motion_samples = base::quantity::MotionSampleCount(1),
                       .count = shared::prim::PointCount(3)}),
      AccelUpdate::kRebuildPoints);
}

// A refit cannot follow a change in the number of points. Three points
// become four, and the device rebuilds.
TEST(PlanAccelUpdateTest, RebuildsItWhenThePointCountChanges) {
  EXPECT_EQ(
      PlanAccelUpdate(RefittableAfter(RefitCount()),
                      shared::prim::ChangeFlags::kPoints,
                      {.motion_samples = base::quantity::MotionSampleCount(2),
                       .count = shared::prim::PointCount(4)}),
      AccelUpdate::kRebuildPoints);
}

// The number of refits in a row has a limit, since the boxes may become looser
// with each. After kMaxRefits refits, the device rebuilds.
TEST(PlanAccelUpdateTest, RebuildsItAfterMaxRefits) {
  EXPECT_EQ(PlanAccelUpdate(RefittableAfter(kMaxRefits),
                            shared::prim::ChangeFlags::kPoints, kPoints),
            AccelUpdate::kRebuildAfterRefits);
}

}  // namespace
}  // namespace umbra::device::memory
