// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of umbra's reader of a guiding field
// (include/umbra/render/backend/guiding/guiding_field.h), against Open PGL's
// own code, which reads the same field on a CPU
// (include/umbra/base/bridge/openpgl/distribution.h).
//
// What a bounce asks a field. A guided bounce chooses the region of its point,
// draws a direction from it, and asks it the density of another direction,
// the one that the material drew, for multiple importance sampling. One query
// of these cases does the three, as a bounce does:
//
// - BM_GuidingFieldRead reads the field with umbra's reader: Choose, Sample,
//   which gives the density of the drawn direction too, and Density.
// - BM_OpenPglRead reads it with Open PGL: it fills its distribution at the
//   point, draws a direction with its density, and gives the density of the
//   other direction. Its SIMD code evaluates eight lobes at once.
//
// With `cosine` 1, each case first multiplies the region's density by the
// cosine with a normal, as a guided bounce does: umbra's TimesCosine, and
// Open PGL's ApplyCosineProduct.
//
// Each case reads two fields, trained before the timed loop from the samples
// of the reader's tests (tests/render/backend/guiding/training_samples.h):
// the room lit through a window, whose regions hold lobes of every width, and
// the box lit by a small bright spot. The queries are 4,096 points of the
// field's box, each with a direction and random numbers, made before the loop.
// So the loop reads the field, and nothing else. A render asks the field at
// points spread over the scene in the same way, from many threads; these cases
// run one.
//
// Each case reports queries per second, and the memory allocations of one pass
// over the queries, which is 0 for umbra's reader.

#include <benchmark/benchmark.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "micro.h"
#include "training_samples.h"
#include "umbra/base/bridge/openpgl/distribution.h"
#include "umbra/base/bridge/openpgl/field.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/uniform_number.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/guiding/field_arrays.h"
#include "umbra/render/backend/guiding/guiding_field.h"

namespace umbra::render::backend::guiding {
namespace {

using ::umbra::base::math::Directionf;
using ::umbra::base::math::Point2f;
using ::umbra::base::math::Pointf;
using ::umbra::base::math::UnitSquare;
using ::umbra::base::math::Vectorf;
using ::umbra::base::math::World;

namespace openpgl = ::umbra::base::bridge::openpgl;

// How many queries a pass of the timed loop asks.
constexpr std::size_t kQueries = 4'096;

// One query: where, toward which direction, and with which random numbers.
struct Query {
  // The point of the bounce.
  Pointf<World> point;
  // The direction whose density the bounce asks.
  Directionf<World> toward;
  // The normal of the surface.
  Directionf<World> normal;
  // The number that chooses the region.
  float choice;
  // The numbers that draw the direction.
  Point2f<UnitSquare> uniform;
};

// A field trained by Open PGL, and the queries asked of it.
struct Fixture {
  // Open PGL's field.
  openpgl::Field field;
  // Its bytes.
  std::vector<std::byte> bytes;
  // The queries, at points of the field's box.
  std::vector<Query> queries;
};

// The direction of the two numbers `u` and `v`, spread evenly on the sphere.
Directionf<World> UniformDirection(float u, float v) {
  const float z = 1 - (2 * u);
  const float ring = std::sqrt(std::max(0.0F, 1 - (z * z)));
  const float angle = 2 * std::numbers::pi_v<float> * v;
  return base::math::Normalized(
             Vectorf<World>(ring * std::cos(angle), ring * std::sin(angle), z))
      .direction;
}

// The queries at kQueries points of `box`.
std::vector<Query> QueriesIn(const base::math::Boxf<World>& box) {
  std::mt19937 generator(3);
  std::uniform_real_distribution<float> uniform(0, 1);
  const Vectorf<World> size = box.Max() - box.Min();
  std::vector<Query> queries;
  queries.reserve(kQueries);
  for (std::size_t i = 0; i < kQueries; ++i) {
    queries.push_back({
        .point = box.Min() + Vectorf<World>(size.x() * uniform(generator),
                                            size.y() * uniform(generator),
                                            size.z() * uniform(generator)),
        .toward = UniformDirection(uniform(generator), uniform(generator)),
        .normal = UniformDirection(uniform(generator), uniform(generator)),
        .choice = std::fmin(uniform(generator),
                            base::quantity::kLargestUniformNumber.Value()),
        .uniform = Point2f<UnitSquare>(uniform(generator), uniform(generator)),
    });
  }
  return queries;
}

// The field of `box`, trained on each of `rounds` in turn, and the queries in
// the box. None when Open PGL fails to train it.
std::optional<Fixture> Make(
    const base::math::Boxf<World>& box,
    const std::vector<std::vector<openpgl::Sample>>& rounds) {
  auto field = openpgl::Field::Create(box);
  if (!field.has_value()) {
    return std::nullopt;
  }
  for (const std::vector<openpgl::Sample>& samples : rounds) {
    if (!field->Train(samples).has_value()) {
      return std::nullopt;
    }
  }
  auto bytes = field->Export();
  if (!bytes.has_value()) {
    return std::nullopt;
  }
  return Fixture{std::move(*field), std::move(*bytes), QueriesIn(box)};
}

// The fixture of the field `which`: 0 for the room, 1 for the small bright
// spot. Each is trained once, at its first use. None when Open PGL fails to
// train it.
const std::optional<Fixture>& FixtureOf(std::int64_t which) {
  static const std::optional<Fixture> room =
      Make({Pointf<World>(0, 0, 0), Pointf<World>(10, 3, 10)},
           {testing::RoomWithAWindow(200'000, 1),
            testing::RoomWithAWindow(200'000, 2)});
  static const std::optional<Fixture> spot =
      Make({Pointf<World>(0, 0, 0), Pointf<World>(10, 10, 10)},
           {testing::SmallBrightSpot(100'000, 1),
            testing::SmallBrightSpot(100'000, 2)});
  return which == 0 ? room : spot;
}

// Reports the queries per second of `state`, and `allocations` per pass.
void Report(benchmark::State& state, std::int64_t allocations) {
  state.SetItemsProcessed(state.iterations() *
                          static_cast<std::int64_t>(kQueries));
  state.counters["allocations_per_pass"] =
      benchmark::Counter(static_cast<double>(allocations));
}

// umbra's reader: Choose, Sample and Density, for each query.
void BM_GuidingFieldRead(benchmark::State& state) {
  const std::optional<Fixture>& fixture = FixtureOf(state.range(0));
  if (!fixture.has_value()) {
    state.SkipWithError("Open PGL cannot train the field");
    return;
  }
  const auto arrays =
      FieldArrays::Read(fixture->bytes, base::bridge::openpgl::kLargestKappa);
  if (!arrays.has_value()) {
    state.SkipWithError(std::string(arrays.error().message()));
    return;
  }
  const GuidingField field = arrays->View();
  const bool times_cosine = state.range(1) != 0;
  const auto pass = [&] {
    float sum = 0;
    for (const Query& query : fixture->queries) {
      std::optional<ChosenRegion> region = field.Choose(
          query.point, base::quantity::UniformNumber(query.choice));
      if (region.has_value()) {
        if (times_cosine) {
          region->TimesCosine(query.normal);
        }
        const FieldSample drawn = region->Sample(query.uniform);
        sum += drawn.density.Value() + region->Density(query.toward).Value();
      }
    }
    benchmark::DoNotOptimize(sum);
  };
  std::int64_t allocations = 0;
  {
    const bench::AllocationCount count;
    pass();
    allocations = count.allocations();
  }
  for (auto _ : state) {
    pass();
  }
  Report(state, allocations);
}
BENCHMARK(BM_GuidingFieldRead)
    ->ArgNames({"field", "cosine"})
    ->ArgsProduct({{0, 1}, {0, 1}})
    ->Apply(bench::Micro);

// Open PGL's code: its distribution filled at the point, a direction drawn,
// and the density of the other direction, for each query.
void BM_OpenPglRead(benchmark::State& state) {
  const std::optional<Fixture>& fixture = FixtureOf(state.range(0));
  if (!fixture.has_value()) {
    state.SkipWithError("Open PGL cannot train the field");
    return;
  }
  auto distribution = openpgl::Distribution::Of(fixture->field);
  if (!distribution.has_value()) {
    state.SkipWithError(std::string(distribution.error().message()));
    return;
  }
  const bool times_cosine = state.range(1) != 0;
  const auto pass = [&] {
    float sum = 0;
    for (const Query& query : fixture->queries) {
      const std::optional<openpgl::Answer> answer = distribution->At(
          query.point, query.choice, query.toward, query.uniform,
          times_cosine ? std::optional(query.normal) : std::nullopt);
      if (answer.has_value()) {
        sum += answer->drawn_density + answer->density;
      }
    }
    benchmark::DoNotOptimize(sum);
  };
  std::int64_t allocations = 0;
  {
    const bench::AllocationCount count;
    pass();
    allocations = count.allocations();
  }
  for (auto _ : state) {
    pass();
  }
  Report(state, allocations);
}
BENCHMARK(BM_OpenPglRead)
    ->ArgNames({"field", "cosine"})
    ->ArgsProduct({{0, 1}, {0, 1}})
    ->Apply(bench::Micro);

}  // namespace
}  // namespace umbra::render::backend::guiding
