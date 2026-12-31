// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the region that a GPU device reads lobe by lobe
// (include/umbra/render/backend/guiding/streamed_region.h). It reads the same
// region as a ChosenRegion, which guiding_field_test.cc checks against Open
// PGL, so the tests compare the two, at points and directions drawn in a room
// lit through a window, on a field that Open PGL trained. They check that:
// - the densities are the ChosenRegion's, within float rounding, with and
//   without the cosine with a normal, with the means fixed and turned toward
//   the point;
// - the directions drawn are the ChosenRegion's, within the rounding of the
//   lobes' weights, but for a few draws whose number falls on the border of
//   two lobes, and their density is the one that the ChosenRegion gives them.

#include "umbra/render/backend/guiding/streamed_region.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <optional>
#include <random>
#include <span>
#include <vector>

#include "training_samples.h"
#include "umbra/base/bridge/openpgl/field.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/uniform_number.h"
#include "umbra/render/backend/guiding/chosen_region.h"
#include "umbra/render/backend/guiding/field_arrays.h"
#include "umbra/render/backend/guiding/field_layout.h"
#include "umbra/render/backend/guiding/guiding_field.h"

namespace umbra::render::backend::guiding {
namespace {

using ::umbra::base::math::Directionf;
using ::umbra::base::math::Point2f;
using ::umbra::base::math::Pointf;
using ::umbra::base::math::UnitSquare;
using ::umbra::base::math::Vectorf;
using ::umbra::base::math::World;
using ::umbra::base::quantity::kLargestUniformNumber;
using ::umbra::base::quantity::UniformNumber;

namespace openpgl = ::umbra::base::bridge::openpgl;

// The box of the room with a window.
const base::math::Boxf<World> kRoom(Pointf<World>(0, 0, 0),
                                    Pointf<World>(10, 3, 10));

// The relative difference allowed between the two regions' densities. They sum
// the same lobes in another order, and the StreamedRegion computes each lobe
// again at each density. Each sum rounds by a few parts in 10⁷, and 10⁻⁵
// leaves room.
constexpr double kRounding = 1e-5;

// A direction drawn with the same density everywhere on the sphere, from the
// two numbers `u` and `v` in [0, 1).
Directionf<World> UniformDirection(float u, float v) {
  const float z = 1 - (2 * u);
  const float ring = std::sqrt(std::max(0.0F, 1 - (z * z)));
  const float angle = 2 * std::numbers::pi_v<float> * v;
  return base::math::Normalized(
             Vectorf<World>(ring * std::cos(angle), ring * std::sin(angle), z))
      .direction;
}

// The field of the room, trained by Open PGL in two rounds of 200,000 samples.
FieldArrays TrainRoom() {
  auto field = openpgl::Field::Create(kRoom);
  EXPECT_TRUE(field.has_value()) << field.error().message();
  for (const unsigned round : {1U, 2U}) {
    const auto trained = field->Train(testing::RoomWithAWindow(200'000, round));
    EXPECT_TRUE(trained.has_value()) << trained.error().message();
  }
  auto bytes = field->Export();
  EXPECT_TRUE(bytes.has_value()) << bytes.error().message();
  auto arrays = FieldArrays::Read(*bytes, openpgl::kLargestKappa);
  EXPECT_TRUE(arrays.has_value()) << arrays.error().message();
  return std::move(*arrays);
}

// The field that the tests share: training it takes a while.
const FieldArrays& Room() {
  static const FieldArrays kField = TrainRoom();
  return kField;
}

// A point of the room, a normal, a direction and four numbers, drawn by the
// tests.
struct Draw {
  Pointf<World> point;
  Directionf<World> normal;
  Directionf<World> direction;
  UniformNumber choice;
  Point2f<UnitSquare> uniform;
};

// The draws of the tests: 20,000 of them, with the seed `seed`.
std::vector<Draw> Draws(std::mt19937::result_type seed) {
  std::mt19937 generator(seed);
  std::uniform_real_distribution<float> uniform(0, 1);
  const Vectorf<World> size = kRoom.Max() - kRoom.Min();
  std::vector<Draw> draws;
  for (int i = 0; i < 20'000; ++i) {
    const Pointf<World> point(
        kRoom.Min().x() + (size.x() * uniform(generator)),
        kRoom.Min().y() + (size.y() * uniform(generator)),
        kRoom.Min().z() + (size.z() * uniform(generator)));
    const Directionf<World> normal =
        UniformDirection(uniform(generator), uniform(generator));
    const Directionf<World> direction =
        UniformDirection(uniform(generator), uniform(generator));
    // The distribution may round a float up to 1, which no uniform number
    // is. It then counts as the largest float below 1.
    const UniformNumber choice(
        std::fmin(uniform(generator), kLargestUniformNumber.Value()));
    const Point2f<UnitSquare> numbers(uniform(generator), uniform(generator));
    draws.push_back({.point = point,
                     .normal = normal,
                     .direction = direction,
                     .choice = choice,
                     .uniform = numbers});
  }
  return draws;
}

// The two regions that the field of `arrays`, read with `parallax`, chooses
// for `draw`, or none where the field has nothing.
struct Pair {
  ChosenRegion chosen;
  StreamedRegion streamed;
};
std::optional<Pair> RegionsOf(const FieldArrays& arrays, Parallax parallax,
                              const Draw& draw) {
  GuidingField field = arrays.View();
  field.parallax = parallax;
  std::optional<ChosenRegion> chosen;
  std::optional<StreamedRegion> streamed;
  field.ChooseInto(chosen, draw.point, draw.choice);
  field.ChooseInto(streamed, draw.point, draw.choice);
  EXPECT_EQ(chosen.has_value(), streamed.has_value());
  if (!chosen.has_value() || !streamed.has_value()) {
    return std::nullopt;
  }
  return Pair{.chosen = *chosen, .streamed = *streamed};
}

// The relative difference of `value` from `expected`.
double RelativeDifference(float value, float expected) {
  return std::abs(static_cast<double>(value) - static_cast<double>(expected)) /
         static_cast<double>(expected);
}

// The densities of both regions match, with means fixed and turned.
TEST(StreamedRegionTest, GivesTheDensitiesOfAChosenRegion) {
  for (const Parallax parallax : {Parallax::kFixed, Parallax::kTurned}) {
    double worst = 0;
    int answered = 0;
    for (const Draw& draw : Draws(91)) {
      const std::optional<Pair> regions = RegionsOf(Room(), parallax, draw);
      if (!regions.has_value()) {
        continue;
      }
      ++answered;
      worst = std::max(
          worst,
          RelativeDifference(regions->streamed.Density(draw.direction).Value(),
                             regions->chosen.Density(draw.direction).Value()));
    }
    EXPECT_GT(answered, 10'000);
    EXPECT_LT(worst, kRounding) << "parallax " << static_cast<int>(parallax);
  }
}

// Times the cosine with a normal, the densities of both regions match.
TEST(StreamedRegionTest, GivesTheDensitiesOfAChosenRegionTimesTheCosine) {
  double worst = 0;
  for (const Draw& draw : Draws(92)) {
    std::optional<Pair> regions = RegionsOf(Room(), Parallax::kTurned, draw);
    if (!regions.has_value()) {
      continue;
    }
    regions->chosen.TimesCosine(draw.normal);
    regions->streamed.TimesCosine(draw.normal);
    worst = std::max(
        worst,
        RelativeDifference(regions->streamed.Density(draw.direction).Value(),
                           regions->chosen.Density(draw.direction).Value()));
  }
  EXPECT_LT(worst, kRounding);
}

// Both regions draw the same direction from the same numbers, times the
// cosine or not, and give it the density that the ChosenRegion gives it. The
// draw stretches the number that chooses a lobe by the lobe's weight, so the
// rounding of the weights, which the two sum in another order, moves a
// direction from a light lobe by up to about 10⁻⁵. A number that falls within
// that rounding of the border between two lobes may choose either, in a few
// draws of the 20,000.
TEST(StreamedRegionTest, DrawsTheDirectionsOfAChosenRegion) {
  constexpr float kSameDirection = 1e-3F;
  for (const bool times_cosine : {false, true}) {
    int drawn = 0;
    int apart = 0;
    double worst = 0;
    for (const Draw& draw : Draws(93)) {
      std::optional<Pair> regions = RegionsOf(Room(), Parallax::kTurned, draw);
      if (!regions.has_value()) {
        continue;
      }
      if (times_cosine) {
        regions->chosen.TimesCosine(draw.normal);
        regions->streamed.TimesCosine(draw.normal);
      }
      const FieldSample expected = regions->chosen.Sample(draw.uniform);
      const FieldSample sample = regions->streamed.Sample(draw.uniform);
      ++drawn;
      if (base::math::Length(sample.direction.AsVector() -
                             expected.direction.AsVector()) > kSameDirection) {
        ++apart;
      }
      worst = std::max(worst,
                       RelativeDifference(
                           sample.density.Value(),
                           regions->chosen.Density(sample.direction).Value()));
    }
    EXPECT_GT(drawn, 10'000);
    EXPECT_LE(apart, drawn / 1'000) << "times the cosine: " << times_cosine;
    EXPECT_LT(worst, kRounding) << "times the cosine: " << times_cosine;
  }
}

}  // namespace
}  // namespace umbra::render::backend::guiding
