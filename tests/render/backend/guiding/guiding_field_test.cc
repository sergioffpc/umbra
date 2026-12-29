// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks how umbra reads a guiding field
// (include/umbra/render/backend/guiding/guiding_field.h). The tests check
// that:
// - the densities match those of Open PGL's own code, for a field that Open
//   PGL trained, within a relative error that grows with the lobes' width κ;
// - the density adds up to 1 over the sphere, in regions with one lobe and
//   with many;
// - the directions drawn follow the density;
// - a point outside the field's box, and a region without lobes, have no
//   answer;
// - the main direction of a region is the mean of its heaviest lobe, turned
//   toward the point;
// - times the cosine with a normal, the density matches Open PGL's, adds up
//   to 1, is the cosine's own lobe for a region that covers the sphere
//   evenly, and the directions drawn follow it.

#include "umbra/render/backend/guiding/guiding_field.h"

#include <gtest/gtest.h>
#include <openpgl/surfacefieldexport.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "chi_square.h"
#include "field_bytes.h"
#include "training_samples.h"
#include "umbra/base/bridge/openpgl/distribution.h"
#include "umbra/base/bridge/openpgl/field.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/uniform_number.h"
#include "umbra/render/backend/guiding/field_arrays.h"

namespace umbra::render::backend::guiding {
namespace {

using ::umbra::base::math::Directionf;
using ::umbra::base::math::Normalf;
using ::umbra::base::math::Point2f;
using ::umbra::base::math::Pointf;
using ::umbra::base::math::UnitSquare;
using ::umbra::base::math::Vectorf;
using ::umbra::base::math::World;
using ::umbra::base::quantity::kLargestUniformNumber;
using ::umbra::base::quantity::UniformNumber;

namespace openpgl = ::umbra::base::bridge::openpgl;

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

// A field that Open PGL trained, and its bytes.
struct Trained {
  openpgl::Field field;
  std::vector<std::byte> bytes;
};

// The field of `box`, trained by Open PGL on each set of `rounds` in turn.
Trained Train(const base::math::Boxf<World>& box,
              const std::vector<std::vector<openpgl::Sample>>& rounds) {
  auto field = openpgl::Field::Create(box);
  EXPECT_TRUE(field.has_value()) << field.error().message();
  for (const std::vector<openpgl::Sample>& samples : rounds) {
    const auto trained = field->Train(samples);
    EXPECT_TRUE(trained.has_value()) << trained.error().message();
  }
  auto bytes = field->Export();
  EXPECT_TRUE(bytes.has_value()) << bytes.error().message();
  return {std::move(*field), std::move(*bytes)};
}

// The field of the room with a window, trained in two rounds of 200,000
// samples. Its lobes reach a κ of about 1,500.
Trained TrainRoom() {
  return Train({Pointf<World>(0, 0, 0), Pointf<World>(10, 3, 10)},
               {testing::RoomWithAWindow(200'000, 1),
                testing::RoomWithAWindow(200'000, 2)});
}

// The field of the box lit by a small bright spot, trained in two rounds of
// 100,000 samples. Its lobes are far narrower than the room's.
Trained TrainSpot() {
  return Train({Pointf<World>(0, 0, 0), Pointf<World>(10, 10, 10)},
               {testing::SmallBrightSpot(100'000, 1),
                testing::SmallBrightSpot(100'000, 2)});
}

// The width κ of the narrowest lobe of `region`.
float NarrowestKappaOf(const ChosenRegion& region) {
  float narrowest = 0;
  for (const Lobe& lobe : region.lobes()) {
    narrowest = std::max(narrowest, lobe.kappa);
  }
  return narrowest;
}

// The relative error allowed between umbra's density and Open PGL's, in a
// region whose narrowest lobe has the width `kappa`. Open PGL takes
// exp(κ (cos θ − 1)), where θ is the angle to the lobe's middle. Near the
// middle, cos θ − 1 is small, and the rounding of cos θ, about 6e-8, is large
// beside it. κ multiplies that rounding: by 1e-4 at κ = 1,000, and by some
// percent at κ = 300,000, the most Open PGL allows. umbra takes the angle more
// exactly, so its density differs from Open PGL's by Open PGL's rounding.
// 2e-7 κ covers the rounding of the cosine with room. 1e-4 covers the rest, in
// wide lobes: the exponential, the sums, and the turn of the lobes toward the
// point.
double ToleranceOf(float kappa) {
  return 1e-4 + (2e-7 * static_cast<double>(kappa));
}

// What MatchesOpenPgl found: the largest relative error, and the width of
// the narrowest lobe of its region.
struct Agreement {
  // How many questions had an answer.
  int answers = 0;
  // The largest relative error.
  double worst = 0;
  // κ of the narrowest lobe of the region of the largest error.
  float kappa = 0;
  // The largest κ of all the regions that answered.
  float widest_kappa = 0;
};

// Asks umbra's reader and Open PGL the density of `trained` at 20,000 points
// that `point` draws, toward the directions that `toward` draws, with four
// numbers that choose the region. Both have an answer at the same points, and
// their densities differ by ToleranceOf the narrowest lobe of the region.
template <typename PointOf, typename DirectionOf>
Agreement MatchesOpenPgl(const Trained& trained, PointOf point,
                         DirectionOf toward) {
  const auto arrays = FieldArrays::Read(trained.bytes, openpgl::kLargestKappa);
  EXPECT_TRUE(arrays.has_value()) << arrays.error().message();
  const GuidingField field = arrays->View();
  auto distribution = openpgl::Distribution::Of(trained.field);
  EXPECT_TRUE(distribution.has_value()) << distribution.error().message();
  std::mt19937 generator(77);
  std::uniform_real_distribution<float> uniform(0, 1);
  Agreement agreement;
  for (int i = 0; i < 20'000; ++i) {
    const Pointf<World> at = point(generator, uniform);
    const Directionf<World> direction = toward(generator, uniform);
    for (const float choice : {0.125F, 0.375F, 0.625F, 0.875F}) {
      const std::optional<openpgl::Answer> expected = distribution->At(
          at, choice, direction, Point2f<UnitSquare>(0.5F, 0.5F));
      const std::optional<ChosenRegion> region =
          field.Choose(at, UniformNumber(choice));
      EXPECT_EQ(region.has_value(), expected.has_value());
      if (!region.has_value() || !expected.has_value()) {
        continue;
      }
      ++agreement.answers;
      const float kappa = NarrowestKappaOf(*region);
      const auto density =
          static_cast<double>(region->Density(direction).Value());
      const auto open_pgl = static_cast<double>(expected->density);
      const double error = std::abs(density - open_pgl) / open_pgl;
      EXPECT_LE(error, ToleranceOf(kappa))
          << "κ " << kappa << ", umbra " << density << ", Open PGL "
          << open_pgl;
      agreement.widest_kappa = std::max(agreement.widest_kappa, kappa);
      if (error > agreement.worst) {
        agreement.worst = error;
        agreement.kappa = kappa;
      }
    }
  }
  return agreement;
}

// Asks umbra's reader and Open PGL the density of `trained` times the cosine
// with a normal, at 20,000 points of `box` and normals and directions drawn
// uniformly, with four numbers that choose the region. Returns the largest
// relative error.
double MatchesOpenPglTimesTheCosine(const Trained& trained,
                                    const base::math::Boxf<World>& box) {
  const auto arrays = FieldArrays::Read(trained.bytes, openpgl::kLargestKappa);
  EXPECT_TRUE(arrays.has_value()) << arrays.error().message();
  const GuidingField field = arrays->View();
  auto distribution = openpgl::Distribution::Of(trained.field);
  EXPECT_TRUE(distribution.has_value()) << distribution.error().message();
  std::mt19937 generator(78);
  std::uniform_real_distribution<float> uniform(0, 1);
  const Vectorf<World> size = box.Max() - box.Min();
  double worst = 0;
  for (int i = 0; i < 20'000; ++i) {
    const Pointf<World> at(box.Min().x() + (size.x() * uniform(generator)),
                           box.Min().y() + (size.y() * uniform(generator)),
                           box.Min().z() + (size.z() * uniform(generator)));
    const Directionf<World> normal =
        UniformDirection(uniform(generator), uniform(generator));
    const Directionf<World> direction =
        UniformDirection(uniform(generator), uniform(generator));
    for (const float choice : {0.125F, 0.375F, 0.625F, 0.875F}) {
      const std::optional<openpgl::Answer> expected = distribution->At(
          at, choice, direction, Point2f<UnitSquare>(0.5F, 0.5F), normal);
      std::optional<ChosenRegion> region =
          field.Choose(at, UniformNumber(choice));
      EXPECT_EQ(region.has_value(), expected.has_value());
      if (!region.has_value() || !expected.has_value()) {
        continue;
      }
      region->TimesCosine(normal);
      const auto density =
          static_cast<double>(region->Density(direction).Value());
      const auto open_pgl = static_cast<double>(expected->density);
      worst = std::max(worst, std::abs(density - open_pgl) / open_pgl);
    }
  }
  return worst;
}

// Records `agreement` in the test's results, under `name`.
void Record(const std::string& name, const Agreement& agreement) {
  ::testing::Test::RecordProperty(name + "_worst_relative_error",
                                  std::to_string(agreement.worst));
  ::testing::Test::RecordProperty(name + "_worst_kappa",
                                  std::to_string(agreement.kappa));
  ::testing::Test::RecordProperty(name + "_largest_kappa",
                                  std::to_string(agreement.widest_kappa));
}

// In the room, at points inside it and a little outside, toward directions
// drawn uniformly, umbra's density matches Open PGL's within ToleranceOf the
// narrowest lobe of the region.
TEST(GuidingFieldTest, MatchesOpenPglsDensitiesInTheRoom) {
  const Agreement agreement = MatchesOpenPgl(
      TrainRoom(),
      [](std::mt19937& generator,
         std::uniform_real_distribution<float>& uniform) {
        return Pointf<World>(-0.2F + (10.4F * uniform(generator)),
                             -0.2F + (3.4F * uniform(generator)),
                             -0.2F + (10.4F * uniform(generator)));
      },
      [](std::mt19937& generator,
         std::uniform_real_distribution<float>& uniform) {
        return UniformDirection(uniform(generator), uniform(generator));
      });
  EXPECT_GT(agreement.answers, 50'000);
  Record("room", agreement);
}

// Under the small bright spot, umbra's density matches Open PGL's within
// ToleranceOf the narrowest lobe, also toward the spot, where narrow lobes
// round the most. Half the directions lie inside the spot, and half anywhere.
// The lobes reach a κ above 10,000.
TEST(GuidingFieldTest, MatchesOpenPglsDensitiesOfNarrowLobes) {
  const Agreement agreement = MatchesOpenPgl(
      TrainSpot(),
      [](std::mt19937& generator,
         std::uniform_real_distribution<float>& uniform) {
        return Pointf<World>(10 * uniform(generator), 10 * uniform(generator),
                             10 * uniform(generator));
      },
      [](std::mt19937& generator,
         std::uniform_real_distribution<float>& uniform) {
        const float turn = 2 * std::numbers::pi_v<float> * uniform(generator);
        return uniform(generator) < 0.5F
                   ? testing::AroundUp(
                         1 - (uniform(generator) * (1 - testing::kSpotCosine)),
                         turn)
                   : UniformDirection(uniform(generator), uniform(generator));
      });
  EXPECT_GT(agreement.answers, 50'000);
  EXPECT_GT(agreement.widest_kappa, 10'000.0F);
  Record("spot", agreement);
}

// In the room, times the cosine with a normal, umbra's density matches Open
// PGL's within 1e-3. Open PGL computes the product's weights with an
// approximate exponential, good to a few parts in 10,000.
TEST(GuidingFieldTest, MatchesOpenPglsDensitiesTimesTheCosine) {
  const double worst = MatchesOpenPglTimesTheCosine(
      TrainRoom(), {Pointf<World>(0, 0, 0), Pointf<World>(10, 3, 10)});
  ::testing::Test::RecordProperty("worst_relative_error",
                                  std::to_string(worst));
  EXPECT_LE(worst, 1e-3);
}

// In a lobe as narrow as Open PGL allows, κ = 320,000, the density keeps its
// precision near the mean, where κ (cos θ − 1) is about −1 and the rounding of
// cos θ would be a few percent of it. The exact density is computed in double
// precision, from the angle between the two directions as floats: c ·
// e^(−2κ sin²(θ/2)).
TEST(GuidingFieldTest, KeepsItsPrecisionInNarrowLobes) {
  constexpr float kKappa = 320'000;
  const auto arrays = FieldArrays::Read(
      testing::OneRegionField(
          {.lobes = {{.direction = {0, 0, 1}, .weight = 1, .kappa = kKappa}}}),
      openpgl::kLargestKappa);
  ASSERT_TRUE(arrays.has_value()) << arrays.error().message();
  const std::optional<ChosenRegion> region =
      arrays->View().Choose(Pointf<World>(0, 0, 0), UniformNumber(0.5F));
  ASSERT_TRUE(region.has_value());
  const double peak = static_cast<double>(kKappa) / (2 * std::numbers::pi);
  for (const float angle : {0.0005F, 0.001F, 0.0017F, 0.0025F, 0.004F}) {
    const Directionf<World> direction =
        base::math::Normalized(
            Vectorf<World>(std::sin(angle), 0, std::cos(angle)))
            .direction;
    const double half = std::atan2(static_cast<double>(direction.x()),
                                   static_cast<double>(direction.z())) /
                        2;
    const double exact = peak * std::exp(-2 * static_cast<double>(kKappa) *
                                         std::sin(half) * std::sin(half));
    EXPECT_NEAR(static_cast<double>(region->Density(direction).Value()), exact,
                1e-4 * exact)
        << "θ " << angle;
  }
}

using integrator::testing::ChartDensity;
using integrator::testing::ChartPoint;

// A whole turn, in radians.
constexpr double kTurn = 2 * std::numbers::pi;

// The rectangle that the chi-square test cuts: cos θ from −1 to 1 and φ from 0
// to 2π, about +z, which cover every direction. A patch of the rectangle covers
// the solid angle of its area, so a density per steradian is also one per
// unit of its area (include/umbra/render/backend/integrator/chi_square.h).
constexpr integrator::testing::SampledRectangle kSphere = {
    .min = {-1.0, 0.0},
    .max = {1.0, kTurn},
    .columns = 40,
    .rows = 40,
};

// The direction at `point` of the chart: cos θ along x and φ along y.
Directionf<World> DirectionAt(const ChartPoint& point) {
  const double ring = std::sqrt(std::max(0.0, 1 - (point.x() * point.x())));
  return base::math::Normalized(
             Vectorf<World>(static_cast<float>(ring * std::cos(point.y())),
                            static_cast<float>(ring * std::sin(point.y())),
                            static_cast<float>(point.x())))
      .direction;
}

// The point of the chart of `direction`.
ChartPoint ChartPointOf(const Directionf<World>& direction) {
  double angle = std::atan2(static_cast<double>(direction.y()),
                            static_cast<double>(direction.x()));
  if (angle < 0) {
    angle += kTurn;
  }
  return {static_cast<double>(direction.z()), angle};
}

// A region of one lobe, of κ 40, whose light lies 3 m from its pivot.
testing::RegionSpec OneLobe() {
  return {.pivot = {0.5F, 0.0F, 0.0F},
          .lobes = {{.direction = {1, 1, 0.2F},
                     .weight = 1,
                     .kappa = 40,
                     .distance = 3}}};
}

// A region of six lobes, from the whole sphere to κ 200. Three of them turn
// toward the point, by their distances. The narrow ones point near the
// equator of the chart, where its cells are as wide on the sphere as they
// are on the chart.
testing::RegionSpec ManyLobes() {
  return {.pivot = {0.5F, 0.0F, 0.0F},
          .lobes = {
              {.direction = {0, 0, 1}, .weight = 0.1F, .kappa = 0},
              {.direction = {0, 1, 1}, .weight = 0.15F, .kappa = 0.5F},
              {.direction = {-1, 0, 0.5F},
               .weight = 0.2F,
               .kappa = 5,
               .distance = 2},
              {.direction = {1, -1, 0.1F},
               .weight = 0.25F,
               .kappa = 30,
               .distance = 0.5F},
              {.direction = {-1, -1, -0.1F}, .weight = 0.2F, .kappa = 120},
              {.direction = {0, 1, -0.2F},
               .weight = 0.1F,
               .kappa = 200,
               .distance = 4},
          }};
}

// The point that the regions of OneLobe and ManyLobes are read at, away from
// their pivot, so that their lobes turn.
constexpr std::array<float, 3> kReadAt = {-0.3F, 0.2F, 0.1F};

// The region of `spec`, in a field whose lobes turn, chosen at kReadAt. The
// arrays outlive the choice.
ChosenRegion ChosenAtReadAt(const FieldArrays& arrays) {
  const std::optional<ChosenRegion> region = arrays.View().Choose(
      Pointf<World>(kReadAt[0], kReadAt[1], kReadAt[2]), UniformNumber(0.5F));
  EXPECT_TRUE(region.has_value());
  return *region;
}

// The arrays of a field of the one region `spec`, whose lobes turn.
FieldArrays ArraysOf(const testing::RegionSpec& spec) {
  auto arrays = FieldArrays::Read(
      testing::OneRegionField(spec, PGL_SURFACE_FIELD_LOOKUP_REGION, 1),
      openpgl::kLargestKappa);
  EXPECT_TRUE(arrays.has_value()) << arrays.error().message();
  return std::move(*arrays);
}

// The density adds up to 1 over the sphere, in a region of one lobe and in
// one of six, whose lobes turn toward the point.
TEST(GuidingFieldTest, IntegratesToOne) {
  for (const testing::RegionSpec& spec : {OneLobe(), ManyLobes()}) {
    SCOPED_TRACE(spec.lobes.size());
    const FieldArrays arrays = ArraysOf(spec);
    const ChosenRegion region = ChosenAtReadAt(arrays);
    const auto density = [&](const ChartPoint& point) {
      return ChartDensity(region.Density(DirectionAt(point)).Value());
    };
    EXPECT_TRUE(integrator::testing::IntegratesToOne(density, kSphere));
  }
}

// The normal that TimesCosine takes in the tests: tilted, so that some lobes
// of ManyLobes point below its horizon.
Directionf<World> TiltedNormal() {
  return base::math::Normalized(Vectorf<World>(0.3F, -0.4F, 0.8F)).direction;
}

// Times the cosine, the density still adds up to 1 over the sphere, in a
// region of one lobe and in one of six.
TEST(GuidingFieldTest, IntegratesToOneTimesTheCosine) {
  for (const testing::RegionSpec& spec : {OneLobe(), ManyLobes()}) {
    SCOPED_TRACE(spec.lobes.size());
    const FieldArrays arrays = ArraysOf(spec);
    ChosenRegion region = ChosenAtReadAt(arrays);
    region.TimesCosine(TiltedNormal());
    const auto density = [&](const ChartPoint& point) {
      return ChartDensity(region.Density(DirectionAt(point)).Value());
    };
    EXPECT_TRUE(integrator::testing::IntegratesToOne(density, kSphere));
  }
}

// A region whose one lobe covers the whole sphere, times the cosine with +z,
// has the density of the lobe that stands for the cosine: κ = 2.18853 about
// +z, c e^(κ (cos θ − 1)) with c = κ / (2π (1 − e^(−2κ))). Its density toward
// +z is c, about 0.3527, and straight away from it c e^(−2κ), about 0.0044.
TEST(GuidingFieldTest, TakesTheCosineAsALobeAboutTheNormal) {
  const FieldArrays arrays =
      ArraysOf({.lobes = {{.direction = {1, 0, 0}, .weight = 1, .kappa = 0}}});
  ChosenRegion region = ChosenAtReadAt(arrays);
  region.TimesCosine(Directionf<World>::FromUnit(Vectorf<World>(0, 0, 1)));
  constexpr double kKappa = 2.18853;
  const double peak =
      kKappa / (2 * std::numbers::pi * (1 - std::exp(-2 * kKappa)));
  EXPECT_NEAR(
      region.Density(Directionf<World>::FromUnit(Vectorf<World>(0, 0, 1)))
          .Value(),
      peak, 1e-5 * peak);
  EXPECT_NEAR(
      region.Density(Directionf<World>::FromUnit(Vectorf<World>(0, 0, -1)))
          .Value(),
      peak * std::exp(-2 * kKappa), 1e-4 * peak * std::exp(-2 * kKappa));
}

// The directions drawn follow the density, in a region of one lobe and in one
// of six, whose lobes turn toward the point.
TEST(GuidingFieldTest, DrawsFromItsDensity) {
  for (const testing::RegionSpec& spec : {OneLobe(), ManyLobes()}) {
    SCOPED_TRACE(spec.lobes.size());
    const FieldArrays arrays = ArraysOf(spec);
    const ChosenRegion region = ChosenAtReadAt(arrays);
    const auto sampler = [&](const Point2f<UnitSquare>& uniform) {
      return ChartPointOf(region.Sample(uniform).direction);
    };
    const auto density = [&](const ChartPoint& point) {
      return ChartDensity(region.Density(DirectionAt(point)).Value());
    };
    EXPECT_TRUE(integrator::testing::FollowsDensity(sampler, density, kSphere,
                                                    200'000));
  }
}

// Times the cosine, the directions drawn still follow the density, in a
// region of one lobe and in one of six.
TEST(GuidingFieldTest, DrawsFromItsDensityTimesTheCosine) {
  for (const testing::RegionSpec& spec : {OneLobe(), ManyLobes()}) {
    SCOPED_TRACE(spec.lobes.size());
    const FieldArrays arrays = ArraysOf(spec);
    ChosenRegion region = ChosenAtReadAt(arrays);
    region.TimesCosine(TiltedNormal());
    const auto sampler = [&](const Point2f<UnitSquare>& uniform) {
      return ChartPointOf(region.Sample(uniform).direction);
    };
    const auto density = [&](const ChartPoint& point) {
      return ChartDensity(region.Density(DirectionAt(point)).Value());
    };
    EXPECT_TRUE(integrator::testing::FollowsDensity(sampler, density, kSphere,
                                                    200'000));
  }
}

// A point outside the field's box has no answer, on each side of it, and so
// has a point with a NaN. Inside, on the faces of the box too, it has one.
TEST(GuidingFieldTest, HasNoAnswerOutsideItsBox) {
  const FieldArrays arrays = ArraysOf(OneLobe());
  const GuidingField field = arrays.View();
  const float nan = std::numeric_limits<float>::quiet_NaN();
  for (const Pointf<World>& outside :
       {Pointf<World>(1.01F, 0, 0), Pointf<World>(0, -1.01F, 0),
        Pointf<World>(0, 0, 1.01F), Pointf<World>(nan, 0, 0)}) {
    EXPECT_FALSE(field.Choose(outside, UniformNumber(0.5F)).has_value());
  }
  for (const Pointf<World>& inside :
       {Pointf<World>(0, 0, 0), Pointf<World>(1, -1, 1)}) {
    EXPECT_TRUE(field.Choose(inside, UniformNumber(0.5F)).has_value());
  }
}

// A region without lobes has no answer, whether the field reads the region
// of the point or one of the nearest.
TEST(GuidingFieldTest, HasNoAnswerInARegionWithoutLobes) {
  for (const PGLSurfaceFieldLookup lookup :
       {PGL_SURFACE_FIELD_LOOKUP_REGION, PGL_SURFACE_FIELD_LOOKUP_NEAREST}) {
    const auto arrays = FieldArrays::Read(testing::OneRegionField({}, lookup),
                                          openpgl::kLargestKappa);
    ASSERT_TRUE(arrays.has_value()) << arrays.error().message();
    EXPECT_FALSE(arrays->View()
                     .Choose(Pointf<World>(0, 0, 0), UniformNumber(0.5F))
                     .has_value());
  }
}

// The tree takes a point to the region of its leaf. The box is cut at x = 0,
// and then its part at or above 0 at y = 0.5. Each region has one narrow lobe
// along its own axis: +x, +y and +z. A point on a cut goes to the part above
// it.
TEST(GuidingFieldTest, FindsTheRegionOfAPoint) {
  const auto region = [](std::array<float, 3> axis) {
    return testing::RegionSpec{
        .lobes = {{.direction = axis, .weight = 1, .kappa = 50}}};
  };
  const auto arrays = FieldArrays::Read(
      testing::FieldOf(
          {testing::CutAt(0, 0, 1), testing::Leaf(0),
           testing::CutAt(1, 0.5F, 3), testing::Leaf(1), testing::Leaf(2)},
          {region({1, 0, 0}), region({0, 1, 0}), region({0, 0, 1})}),
      openpgl::kLargestKappa);
  ASSERT_TRUE(arrays.has_value()) << arrays.error().message();
  const GuidingField field = arrays->View();
  const auto axis_of = [&](const Pointf<World>& point) {
    const std::optional<ChosenRegion> chosen =
        field.Choose(point, UniformNumber(0.5F));
    EXPECT_TRUE(chosen.has_value());
    return chosen->lobes().front().mean;
  };
  EXPECT_EQ(axis_of(Pointf<World>(-0.5F, 0.9F, 0)).x(), 1.0F);
  EXPECT_EQ(axis_of(Pointf<World>(0.5F, 0.2F, 0)).y(), 1.0F);
  EXPECT_EQ(axis_of(Pointf<World>(0, 0.5F, 0)).z(), 1.0F);
  EXPECT_EQ(axis_of(Pointf<World>(0, 0.4F, 0)).y(), 1.0F);
}

// A normal that faces `x`, `y`, `z`.
Normalf<World> Facing(float x, float y, float z) {
  return Normalf<World>::Along(Vectorf<World>(x, y, z));
}

// The main direction is the mean of the heaviest lobe, turned toward the
// point. In ManyLobes it is the lobe of weight 0.25, whose light lies 0.5 m
// from the pivot (0.5, 0, 0) along (1, −1, 0.1). Read at kReadAt, on a
// surface that faces +X, the main direction points from there to that light.
// A lighter lobe that is wider or narrower does not count.
TEST(GuidingFieldTest, TakesTheHeaviestLobeTurnedAsItsMainDirection) {
  const FieldArrays arrays = ArraysOf(ManyLobes());
  const Pointf<World> at(kReadAt[0], kReadAt[1], kReadAt[2]);
  const Vectorf<World> along =
      base::math::Normalized(Vectorf<World>(1, -1, 0.1F)).direction.AsVector();
  const Pointf<World> light = Pointf<World>(0.5F, 0, 0) + (0.5F * along);
  const Directionf<World> expected =
      base::math::Normalized(light - at).direction;

  const std::optional<Directionf<World>> main =
      arrays.View().MainDirection(at, Facing(1, 0, 0));

  ASSERT_TRUE(main.has_value());
  EXPECT_NEAR(main->x(), expected.x(), 1e-5F);
  EXPECT_NEAR(main->y(), expected.y(), 1e-5F);
  EXPECT_NEAR(main->z(), expected.z(), 1e-5F);
}

// Only the lobes in front of the surface count. Read at kReadAt on a surface
// that faces −X, the lobe of weight 0.25 points behind it, and so do the lobes
// along +Y and +Z, which run along the surface. Of the two lobes of weight 0.2
// in front, the first gives the main direction: its light lies 2 m from the
// pivot (0.5, 0, 0) along (−1, 0, 0.5).
TEST(GuidingFieldTest, TakesTheHeaviestLobeInFrontOfTheSurface) {
  const FieldArrays arrays = ArraysOf(ManyLobes());
  const Pointf<World> at(kReadAt[0], kReadAt[1], kReadAt[2]);
  const Vectorf<World> along =
      base::math::Normalized(Vectorf<World>(-1, 0, 0.5F)).direction.AsVector();
  const Pointf<World> light = Pointf<World>(0.5F, 0, 0) + (2.0F * along);
  const Directionf<World> expected =
      base::math::Normalized(light - at).direction;

  const std::optional<Directionf<World>> main =
      arrays.View().MainDirection(at, Facing(-1, 0, 0));

  ASSERT_TRUE(main.has_value());
  EXPECT_NEAR(main->x(), expected.x(), 1e-5F);
  EXPECT_NEAR(main->y(), expected.y(), 1e-5F);
  EXPECT_NEAR(main->z(), expected.z(), 1e-5F);
}

// The main direction comes from the region of the point. In the tree of
// FindsTheRegionOfAPoint, each region's one lobe points along its own axis,
// and has no distance, so it does not turn.
TEST(GuidingFieldTest, TakesTheMainDirectionOfTheRegionOfAPoint) {
  const auto region = [](std::array<float, 3> axis) {
    return testing::RegionSpec{
        .lobes = {{.direction = axis, .weight = 1, .kappa = 50}}};
  };
  const auto arrays = FieldArrays::Read(
      testing::FieldOf(
          {testing::CutAt(0, 0, 1), testing::Leaf(0),
           testing::CutAt(1, 0.5F, 3), testing::Leaf(1), testing::Leaf(2)},
          {region({1, 0, 0}), region({0, 1, 0}), region({0, 0, 1})}),
      openpgl::kLargestKappa);
  ASSERT_TRUE(arrays.has_value()) << arrays.error().message();
  const GuidingField field = arrays->View();
  const auto main_of = [&](const Pointf<World>& point) {
    const std::optional<Directionf<World>> main =
        field.MainDirection(point, Facing(1, 1, 1));
    EXPECT_TRUE(main.has_value());
    return main.has_value() ? main->AsVector() : Vectorf<World>();
  };
  EXPECT_EQ(main_of(Pointf<World>(-0.5F, 0.9F, 0)).x(), 1.0F);
  EXPECT_EQ(main_of(Pointf<World>(0.5F, 0.2F, 0)).y(), 1.0F);
  EXPECT_EQ(main_of(Pointf<World>(0.5F, 0.9F, 0)).z(), 1.0F);
}

// Where Choose has no answer, nor has MainDirection: outside the field's
// box, and in a region without lobes, whether the field reads the region of
// the point or one of the nearest. Nor has it where every lobe points behind
// the surface.
TEST(GuidingFieldTest, HasNoMainDirectionWhereItHasNoAnswer) {
  const FieldArrays arrays = ArraysOf(OneLobe());
  EXPECT_FALSE(arrays.View()
                   .MainDirection(Pointf<World>(1.01F, 0, 0), Facing(0, 0, 1))
                   .has_value());
  const Pointf<World> at(kReadAt[0], kReadAt[1], kReadAt[2]);
  EXPECT_TRUE(arrays.View().MainDirection(at, Facing(1, 1, 0)).has_value());
  EXPECT_FALSE(arrays.View().MainDirection(at, Facing(-1, -1, 0)).has_value());
  for (const PGLSurfaceFieldLookup lookup :
       {PGL_SURFACE_FIELD_LOOKUP_REGION, PGL_SURFACE_FIELD_LOOKUP_NEAREST}) {
    const auto empty = FieldArrays::Read(testing::OneRegionField({}, lookup),
                                         openpgl::kLargestKappa);
    ASSERT_TRUE(empty.has_value()) << empty.error().message();
    EXPECT_FALSE(empty->View()
                     .MainDirection(Pointf<World>(0, 0, 0), Facing(0, 0, 1))
                     .has_value());
  }
}

// Each direction drawn from the trained room has the density that Density
// gives for it, above 0, from the same region.
TEST(GuidingFieldTest, DrawsWhatItsDensitySays) {
  const Trained room = TrainRoom();
  const auto arrays = FieldArrays::Read(room.bytes, openpgl::kLargestKappa);
  ASSERT_TRUE(arrays.has_value()) << arrays.error().message();
  const GuidingField field = arrays->View();
  std::mt19937 generator(5);
  std::uniform_real_distribution<float> uniform(0, 1);
  int draws = 0;
  for (int point = 0; point < 20'000; ++point) {
    const Pointf<World> at(10 * uniform(generator), 3 * uniform(generator),
                           10 * uniform(generator));
    const std::optional<ChosenRegion> region = field.Choose(
        at, UniformNumber(
                std::fmin(uniform(generator), kLargestUniformNumber.Value())));
    if (!region.has_value()) {
      continue;
    }
    ++draws;
    const FieldSample sample = region->Sample(
        Point2f<UnitSquare>(uniform(generator), uniform(generator)));
    EXPECT_TRUE(base::math::IsUnitLength(sample.direction));
    EXPECT_GT(sample.density.Value(), 0.0F);
    EXPECT_EQ(sample.density, region->Density(sample.direction));
  }
  EXPECT_GT(draws, 15'000);
}

}  // namespace
}  // namespace umbra::render::backend::guiding
