// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the decision to keep, refit or rebuild a prototype's
// acceleration structure at an update (see
// include/umbra/device/accel_update.h). A refit is only sound when the
// tree's leaves still match the triangles and their points, and only cheap
// while its boxes stay tight. Each test takes one reason in the decision's
// order and checks that it gives its answer: a refit exactly when the
// structure can be refitted, the triangles and the number of motion samples
// and points are unchanged, and fewer than kMaxRefits refits came before,
// so that no device refits a tree a refit cannot follow nor lets its
// bounds loosen without end.

#include "umbra/device/accel_update.h"

#include <gtest/gtest.h>

#include <array>
#include <span>

#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"

namespace umbra::device {
namespace {

// The points of a prototype that moves: two motion samples of three points.
constexpr AccelPoints kPoints{.motion_samples = 2, .count = 3};

// A refittable acceleration structure built from kPoints, refitted
// `refits` times since.
HeldAccel RefittableAfter(int refits) {
  return {
      .kind = AccelKind::kRefittable,
      .points = kPoints,
      .refits = refits,
  };
}

TEST(AccelPointsOfTest, CountsTheMotionSamplesAndThePointsOfEach) {
  const std::array<Float3, 3> first{};
  const std::array<Float3, 3> second{};
  const std::array<std::span<const Float3>, 2> samples = {first, second};
  Prototype prototype;
  prototype.points = samples;
  EXPECT_EQ(AccelPointsOf(prototype), kPoints);
}

TEST(AccelPointsOfTest, CountsNothingWithoutPoints) {
  EXPECT_EQ(AccelPointsOf(Prototype{}), AccelPoints{});
}

// A primvar changes no box, so no structure is touched.
TEST(PlanAccelUpdateTest, KeepsItWhenNeitherTopologyNorPointsChange) {
  EXPECT_EQ(
      PlanAccelUpdate(RefittableAfter(0), ChangeFlags::kPrimvars, kPoints),
      AccelUpdate::kKeep);
}

// New triangles come with new points: the topology wins over the points.
TEST(PlanAccelUpdateTest, RebuildsItWhenTheTopologyChanges) {
  EXPECT_EQ(
      PlanAccelUpdate(RefittableAfter(0),
                      ChangeFlags::kTopology | ChangeFlags::kPoints, kPoints),
      AccelUpdate::kRebuildTopology);
}

TEST(PlanAccelUpdateTest, RebuildsAStaticOneToBeRefitted) {
  const HeldAccel held{
      .kind = AccelKind::kStatic,
      .points = kPoints,
      .refits = 0,
  };
  EXPECT_EQ(PlanAccelUpdate(held, ChangeFlags::kPoints, kPoints),
            AccelUpdate::kRebuildToRefit);
}

// It refits from the first refit up to the last one kMaxRefits allows.
TEST(PlanAccelUpdateTest, RefitsARefittableOne) {
  EXPECT_EQ(PlanAccelUpdate(RefittableAfter(0), ChangeFlags::kPoints, kPoints),
            AccelUpdate::kRefit);
  EXPECT_EQ(PlanAccelUpdate(RefittableAfter(kMaxRefits - 1),
                            ChangeFlags::kPoints, kPoints),
            AccelUpdate::kRefit);
}

TEST(PlanAccelUpdateTest, RebuildsItWhenTheMotionSamplesChange) {
  EXPECT_EQ(PlanAccelUpdate(RefittableAfter(0), ChangeFlags::kPoints,
                            {.motion_samples = 1, .count = 3}),
            AccelUpdate::kRebuildPoints);
}

TEST(PlanAccelUpdateTest, RebuildsItWhenThePointCountChanges) {
  EXPECT_EQ(PlanAccelUpdate(RefittableAfter(0), ChangeFlags::kPoints,
                            {.motion_samples = 2, .count = 4}),
            AccelUpdate::kRebuildPoints);
}

TEST(PlanAccelUpdateTest, RebuildsItAfterMaxRefits) {
  EXPECT_EQ(PlanAccelUpdate(RefittableAfter(kMaxRefits), ChangeFlags::kPoints,
                            kPoints),
            AccelUpdate::kRebuildAfterRefits);
}

}  // namespace
}  // namespace umbra::device
