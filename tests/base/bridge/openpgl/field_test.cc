// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks how the Open PGL bridge trains a guiding field
// (include/umbra/base/bridge/openpgl/field.h). The tests check that:
// - a field trained on light from one direction has a high density toward it;
// - the same samples give a field that answers the same, with one thread and
//   with many, and in another order;
// - no sample, samples without light and samples that break a rule are
//   errors, which leave a trained field as it was and print nothing;
// - a field that has learned nothing cannot be exported;
// - bounds that are not finite, or empty, are errors.
//
// The tests read the exported bytes with a small reader of their own, which
// follows Open PGL's header of the layout.

#include "umbra/base/bridge/openpgl/field.h"

#include <gtest/gtest.h>
#include <oneapi/tbb/task_arena.h>
#include <openpgl/surfacefieldexport.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::bridge::openpgl {
namespace {

using ::umbra::base::core::ErrorCode;
using ::umbra::base::math::Boxf;
using ::umbra::base::math::Directionf;
using ::umbra::base::math::Pointf;
using ::umbra::base::math::Vectorf;
using ::umbra::base::math::World;
using ::umbra::base::quantity::Meters;

// The density per steradian of a field that sends bounces the same way in
// every direction: 1 over the 4π steradians of the sphere.
constexpr float kUniformDensity = 1.0F / (4.0F * std::numbers::pi_v<float>);

// A box of 10 m on each side, from the origin.
Boxf<World> Cube() {
  return {Pointf<World>(0, 0, 0), Pointf<World>(10, 10, 10)};
}

// A direction drawn with the same density everywhere on the sphere, from the
// two numbers `u` and `v` in [0, 1).
Directionf<World> UniformDirection(float u, float v) {
  const float z = 1 - (2 * u);
  const float ring = std::sqrt(std::max(0.0F, 1 - (z * z)));
  const float angle = 2 * std::numbers::pi_v<float> * v;
  return math::Normalization<World, float>(
             Vectorf<World>(ring * std::cos(angle), ring * std::sin(angle), z))
      .direction;
}

// `count` samples at points of the cube, of directions drawn uniformly. Light
// of 100 comes from within about 18 degrees of straight up, +z, and none from
// anywhere else.
std::vector<Sample> LightFromAbove(std::size_t count, unsigned seed) {
  std::mt19937 generator(seed);
  std::uniform_real_distribution<float> uniform(0, 1);
  std::vector<Sample> samples;
  samples.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    const Pointf<World> position(10 * uniform(generator),
                                 10 * uniform(generator),
                                 10 * uniform(generator));
    const Directionf<World> direction =
        UniformDirection(uniform(generator), uniform(generator));
    samples.push_back({
        .position = position,
        .direction = direction,
        .light = direction.z() > 0.95F ? 100.0F : 0.0F,
        .density = kUniformDensity,
        .distance = Meters<float>(5),
    });
  }
  return samples;
}

// The three numbers of `values`, in an array that knows its size.
std::array<float, 3> Triple(const float (&values)[3]) {
  return {values[0], values[1], values[2]};
}

// `count` samples of a room of 10 m × 3 m × 10 m, lit through a window of
// 1 m × 1 m in the wall x = 0. Each sample lies on a wall, the floor or the
// ceiling. A fifth of them see the window, which sends light of 50, and the
// rest see another point of the room, which sends a dim light that varies.
// The densities and the light vary from sample to sample.
std::vector<Sample> RoomWithAWindow(std::size_t count, unsigned seed) {
  std::mt19937 generator(seed);
  std::uniform_real_distribution<float> uniform(0, 1);
  const std::array<float, 3> size = {10, 3, 10};
  std::vector<Sample> samples;
  samples.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    std::array<float, 3> from = {10 * uniform(generator),
                                 3 * uniform(generator),
                                 10 * uniform(generator)};
    const auto face = std::min<std::size_t>(
        static_cast<std::size_t>(6 * uniform(generator)), 5);
    from[face / 2] = face % 2 == 0 ? 0.0F : size[face / 2];
    std::array<float, 3> to{};
    float light = 0;
    if (uniform(generator) < 0.2F) {
      to = {0, 1 + uniform(generator), 4.5F + uniform(generator)};
      light = 50;
    } else {
      to = {10 * uniform(generator), 3 * uniform(generator),
            10 * uniform(generator)};
      light = 0.3F * (1 + (std::sin(to[0]) * std::cos(to[2])));
    }
    const math::Normalization<World, float> toward(
        Vectorf<World>(to[0] - from[0], to[1] - from[1], to[2] - from[2]));
    const float density = 0.1F + (0.3F * uniform(generator));
    samples.push_back({
        .position = Pointf<World>(from[0], from[1], from[2]),
        .direction = toward.direction,
        .light = (light * uniform(generator)) + 1e-3F,
        .density = density,
        .distance = Meters<float>(toward.length + 1e-4F),
    });
  }
  return samples;
}

// The box of the room.
Boxf<World> Room() {
  return {Pointf<World>(0, 0, 0), Pointf<World>(10, 3, 10)};
}

// A reader of the exported bytes, by the steps that Open PGL's header
// describes.
class Reader {
 public:
  // Reads `bytes`, which outlive it.
  explicit Reader(std::span<const std::byte> bytes)
      : bytes_(bytes), header_(At<PGLSurfaceFieldHeader>(0, 0)) {}

  // The number of regions of the field.
  [[nodiscard]] std::uint32_t regions() const { return header_.numRegions; }

  // The density per steradian of the field at `point`, toward `direction`,
  // with `u` choosing among the neighbours. None where the field has no
  // answer.
  [[nodiscard]] std::optional<float> DensityOf(
      const Pointf<World>& point, const Directionf<World>& direction,
      float u) const {
    const std::array<float, 3> p = {point.x(), point.y(), point.z()};
    const std::optional<std::uint32_t> region = RegionOf(p, u);
    if (!region.has_value()) {
      return std::nullopt;
    }
    const auto found =
        At<PGLSurfaceFieldRegion>(header_.regionsOffset, *region);
    if (found.numLobes == 0) {
      return std::nullopt;
    }
    float density = 0;
    for (std::uint32_t k = 0; k < found.numLobes; ++k) {
      const auto lobe =
          At<PGLSurfaceFieldLobe>(header_.lobesOffset, found.firstLobe + k);
      const std::array<float, 3> mean = MeanOf(found, lobe, p);
      const float cosine = (mean[0] * direction.x()) +
                           (mean[1] * direction.y()) +
                           (mean[2] * direction.z());
      density += lobe.weight * lobe.normalization *
                 std::exp(lobe.kappa * std::min(cosine - 1, 0.0F));
    }
    return density;
  }

 private:
  // The element `index` of the array at `offset`.
  template <typename T>
  [[nodiscard]] T At(std::uint64_t offset, std::uint32_t index) const {
    std::array<std::byte, sizeof(T)> value{};
    std::ranges::copy(bytes_.subspan(offset + (index * sizeof(T)), sizeof(T)),
                      value.begin());
    return std::bit_cast<T>(value);
  }

  // The region that answers at `p`, with `u` choosing among the 4 nearest
  // neighbours.
  [[nodiscard]] std::optional<std::uint32_t> RegionOf(
      const std::array<float, 3>& p, float u) const {
    const std::array<float, 3> lower = Triple(header_.boundsLower);
    const std::array<float, 3> upper = Triple(header_.boundsUpper);
    for (std::size_t axis = 0; axis < 3; ++axis) {
      if (!(p[axis] >= lower[axis] && p[axis] <= upper[axis])) {
        return std::nullopt;
      }
    }
    std::uint32_t node = 0;
    PGLSurfaceFieldNode current =
        At<PGLSurfaceFieldNode>(header_.nodesOffset, 0);
    while ((current.axisAndIndex >> 30U) != 3) {
      const std::uint32_t axis = current.axisAndIndex >> 30U;
      node = (current.axisAndIndex & 0x3fffffffU) +
             (p[axis] >= current.splitPosition ? 1 : 0);
      current = At<PGLSurfaceFieldNode>(header_.nodesOffset, node);
    }
    const std::uint32_t own = current.axisAndIndex & 0x3fffffffU;
    if (header_.lookup == PGL_SURFACE_FIELD_LOOKUP_REGION) {
      return own;
    }
    const auto region = At<PGLSurfaceFieldRegion>(header_.regionsOffset, own);
    std::vector<std::uint32_t> order;
    for (std::uint32_t i = 0; i < region.numNeighbours; ++i) {
      const auto neighbour = At<PGLSurfaceFieldNeighbour>(
          header_.neighboursOffset, region.firstNeighbour + i);
      const std::array<float, 3> position = Triple(neighbour.position);
      float squared = 0;
      for (std::size_t axis = 0; axis < 3; ++axis) {
        const float gap = position[axis] - p[axis];
        squared += gap * gap;
      }
      // Open PGL breaks ties by the neighbour's number, in the low 3 bits.
      order.push_back((std::bit_cast<std::uint32_t>(squared) & ~7U) | i);
    }
    std::ranges::sort(order);
    const auto choices = std::min<std::uint32_t>(4, region.numNeighbours);
    const auto chosen =
        std::min(static_cast<std::uint32_t>(u * static_cast<float>(choices)),
                 choices - 1);
    return At<PGLSurfaceFieldNeighbour>(
               header_.neighboursOffset,
               region.firstNeighbour + (order[chosen] & 7U))
        .region;
  }

  // The direction of `lobe` of `region`, seen from `p`.
  [[nodiscard]] std::array<float, 3> MeanOf(
      const PGLSurfaceFieldRegion& region, const PGLSurfaceFieldLobe& lobe,
      const std::array<float, 3>& p) const {
    const std::array<float, 3> mean = Triple(lobe.direction);
    const std::array<float, 3> pivot = Triple(region.pivot);
    if (header_.parallax == 0 || !(lobe.distance > 0) ||
        !std::isfinite(lobe.distance)) {
      return mean;
    }
    std::array<float, 3> toward{};
    float pivot_gap = 0;
    float length = 0;
    for (std::size_t axis = 0; axis < 3; ++axis) {
      const float gap = pivot[axis] - p[axis];
      pivot_gap += gap * gap;
      toward[axis] = (mean[axis] * lobe.distance) + gap;
      length += toward[axis] * toward[axis];
    }
    length = std::sqrt(length);
    if (std::sqrt(pivot_gap) < __FLT_EPSILON__ || !(length > __FLT_EPSILON__)) {
      return mean;
    }
    return {toward[0] / length, toward[1] / length, toward[2] / length};
  }

  // The bytes it reads.
  std::span<const std::byte> bytes_;
  // Their header.
  PGLSurfaceFieldHeader header_;
};

// A field trained on light that comes from straight up, +z, sends many
// bounces up, and few down. In the middle of the cube, its density toward +z
// is over 10 times the uniform density, and toward -z below it. The ideal
// field would send every bounce into the cone of light: about 40 times the
// uniform density.
TEST(FieldTest, LearnsTheDirectionLightComesFrom) {
  auto field = Field::Create(Cube());
  ASSERT_TRUE(field.has_value()) << field.error().message();
  ASSERT_TRUE(field->Train(LightFromAbove(100'000, 1)).has_value());
  const auto bytes = field->Export();
  ASSERT_TRUE(bytes.has_value()) << bytes.error().message();

  const Reader reader(*bytes);
  const Pointf<World> middle(5, 5, 5);
  const Directionf<World> up = Directionf<World>::FromUnit({0, 0, 1});
  const auto toward_light = reader.DensityOf(middle, up, 0.5F);
  const auto away = reader.DensityOf(middle, -up, 0.5F);
  ASSERT_TRUE(toward_light.has_value());
  ASSERT_TRUE(away.has_value());
  EXPECT_GT(*toward_light, 10 * kUniformDensity);
  EXPECT_LT(*away, kUniformDensity);
}

// The regions of a field's export are those its header counts, and bytes too
// few for a header hold none.
TEST(FieldTest, CountsTheRegionsOfAnExport) {
  auto field = Field::Create(Cube());
  ASSERT_TRUE(field.has_value()) << field.error().message();
  ASSERT_TRUE(field->Train(LightFromAbove(100'000, 1)).has_value());
  const auto bytes = field->Export();
  ASSERT_TRUE(bytes.has_value()) << bytes.error().message();
  const Reader reader(*bytes);
  ASSERT_GT(reader.regions(), 0U);

  EXPECT_EQ(RegionsOf(*bytes).Value(), reader.regions());
  EXPECT_EQ(RegionsOf(std::span(*bytes).first(8)).Value(), 0U);
}

// Light from infinitely far, such as a dome's, trains lobes as light from
// near does. The case is the light from straight up of
// LearnsTheDirectionLightComesFrom, at a distance of infinity: the field
// sends many bounces up and few down.
TEST(FieldTest, LearnsTheDirectionOfLightFromInfinitelyFar) {
  std::vector<Sample> samples = LightFromAbove(100'000, 1);
  for (Sample& sample : samples) {
    sample.distance = Meters<float>(std::numeric_limits<float>::infinity());
  }
  auto field = Field::Create(Cube());
  ASSERT_TRUE(field.has_value()) << field.error().message();
  const auto trained = field->Train(samples);
  ASSERT_TRUE(trained.has_value()) << trained.error().message();
  const auto bytes = field->Export();
  ASSERT_TRUE(bytes.has_value()) << bytes.error().message();

  const Reader reader(*bytes);
  const Pointf<World> middle(5, 5, 5);
  const Directionf<World> up = Directionf<World>::FromUnit({0, 0, 1});
  const auto toward_light = reader.DensityOf(middle, up, 0.5F);
  const auto away = reader.DensityOf(middle, -up, 0.5F);
  ASSERT_TRUE(toward_light.has_value());
  ASSERT_TRUE(away.has_value());
  EXPECT_GT(*toward_light, 10 * kUniformDensity);
  EXPECT_LT(*away, kUniformDensity);
}

// The field trained from `rounds`, one set of samples after another, in an
// arena of `threads` threads.
std::vector<std::byte> TrainedField(
    int threads, std::span<const std::vector<Sample>> rounds) {
  std::vector<std::byte> bytes;
  tbb::task_arena arena(threads);
  arena.execute([&] {
    auto field = Field::Create(Room());
    ASSERT_TRUE(field.has_value()) << field.error().message();
    for (const std::vector<Sample>& samples : rounds) {
      const auto trained = field->Train(samples);
      ASSERT_TRUE(trained.has_value()) << trained.error().message();
    }
    auto exported = field->Export();
    ASSERT_TRUE(exported.has_value()) << exported.error().message();
    bytes = std::move(*exported);
  });
  return bytes;
}

// The answers of the field in `bytes` to the same questions: densities at
// points of the room and a little outside it, toward directions drawn
// uniformly, with 4 numbers that choose among the neighbours. -1 stands for no
// answer.
std::vector<float> AnswersOf(std::span<const std::byte> bytes) {
  const Reader reader(bytes);
  std::mt19937 generator(77);
  std::uniform_real_distribution<float> uniform(0, 1);
  std::vector<float> answers;
  for (int point = 0; point < 5'000; ++point) {
    const Pointf<World> at(-0.2F + (10.4F * uniform(generator)),
                           -0.2F + (3.4F * uniform(generator)),
                           -0.2F + (10.4F * uniform(generator)));
    const Directionf<World> toward =
        UniformDirection(uniform(generator), uniform(generator));
    for (const float u : {0.125F, 0.375F, 0.625F, 0.875F}) {
      answers.push_back(reader.DensityOf(at, toward, u).value_or(-1.0F));
    }
  }
  return answers;
}

// The same samples give a field that answers the same: with 1 thread, with 8,
// with all of the machine's, and with the samples in another order. Two rounds
// of 200,000 samples train a field of many regions. Its 20,000 answers are
// compared one by one, and none may differ by more than a millionth.
TEST(FieldTest, AnswersTheSameWithAnyThreadsAndOrder) {
  std::vector<std::vector<Sample>> rounds = {RoomWithAWindow(200'000, 1),
                                             RoomWithAWindow(200'000, 2)};
  const std::vector<std::byte> one_thread = TrainedField(1, rounds);
  ASSERT_FALSE(one_thread.empty());
  ASSERT_GT(Reader(one_thread).regions(), 8U);
  const std::vector<float> expected = AnswersOf(one_thread);
  ASSERT_GT(std::ranges::count_if(expected, [](float x) { return x > 0; }),
            10'000);

  std::vector<std::vector<Sample>> shuffled = rounds;
  std::mt19937 generator(9);
  for (std::vector<Sample>& samples : shuffled) {
    std::ranges::shuffle(samples, generator);
  }
  const int all = tbb::this_task_arena::max_concurrency();
  for (const auto& [threads, samples, what] :
       {std::tuple{8, &rounds, "8 threads"},
        std::tuple{all, &rounds, "all threads"},
        std::tuple{all, &shuffled, "another order"}}) {
    const std::vector<float> answers =
        AnswersOf(TrainedField(threads, *samples));
    ASSERT_EQ(answers.size(), expected.size());
    std::size_t differ = 0;
    for (std::size_t i = 0; i < answers.size(); ++i) {
      if (std::abs(answers[i] - expected[i]) > 1e-6F * std::abs(expected[i])) {
        ++differ;
      }
    }
    EXPECT_EQ(differ, 0U) << what;
  }
}

// A field that has learned nothing cannot be exported. The export fails with
// kFailedPrecondition, and Open PGL prints nothing to the standard output.
TEST(FieldTest, CannotExportAFieldThatLearnedNothing) {
  const auto field = Field::Create(Cube());
  ASSERT_TRUE(field.has_value()) << field.error().message();
  testing::internal::CaptureStdout();
  const auto bytes = field->Export();
  EXPECT_EQ(testing::internal::GetCapturedStdout(), "");
  ASSERT_FALSE(bytes.has_value());
  EXPECT_EQ(bytes.error().code(), ErrorCode::kFailedPrecondition);
}

// A training from no sample fails with kInvalidArgument. The field has still
// learned nothing, and prints nothing.
TEST(FieldTest, NoSampleIsAnError) {
  auto field = Field::Create(Cube());
  ASSERT_TRUE(field.has_value()) << field.error().message();
  testing::internal::CaptureStdout();
  const auto trained = field->Train({});
  const auto bytes = field->Export();
  EXPECT_EQ(testing::internal::GetCapturedStdout(), "");
  ASSERT_FALSE(trained.has_value());
  EXPECT_EQ(trained.error().code(), ErrorCode::kInvalidArgument);
  ASSERT_FALSE(bytes.has_value());
  EXPECT_EQ(bytes.error().code(), ErrorCode::kFailedPrecondition);
}

// The field trained once on the light from above, and its bytes.
struct TrainedOnce {
  Field field;
  std::vector<std::byte> bytes;
};

// A field trained once on the light from above.
TrainedOnce TrainOnce() {
  auto field = Field::Create(Cube());
  EXPECT_TRUE(field.has_value()) << field.error().message();
  EXPECT_TRUE(field->Train(LightFromAbove(20'000, 3)).has_value());
  auto bytes = field->Export();
  EXPECT_TRUE(bytes.has_value()) << bytes.error().message();
  return {std::move(*field), std::move(*bytes)};
}

// Samples that carry no light at all teach nothing. Their training fails with
// kInvalidArgument, prints nothing, and leaves the field that an earlier
// training made: it exports the same bytes.
TEST(FieldTest, SamplesWithoutLightAreAnError) {
  TrainedOnce trained = TrainOnce();
  std::vector<Sample> black = LightFromAbove(20'000, 4);
  for (Sample& sample : black) {
    sample.light = 0;
  }
  testing::internal::CaptureStdout();
  const auto result = trained.field.Train(black);
  EXPECT_EQ(testing::internal::GetCapturedStdout(), "");
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_EQ(trained.field.Export(), trained.bytes);
}

// A sample that breaks a rule of Sample fails the training with
// kInvalidArgument, which names the sample. The field stays as an earlier
// training left it, and nothing is printed. Each case breaks sample 3 of
// 1,000 in one way: a number that is not finite, a light below 0, a density
// or a distance that is not above 0, a distance that is not a number, a
// direction that is not one, or a light
// so much larger than its density that their ratio is not finite.
TEST(FieldTest, ASampleThatBreaksARuleIsAnError) {
  constexpr float kNan = std::numeric_limits<float>::quiet_NaN();
  constexpr float kInfinity = std::numeric_limits<float>::infinity();
  const std::vector<void (*)(Sample&)> breaks = {
      [](Sample& sample) { sample.position = Pointf<World>(kNan, 1, 1); },
      [](Sample& sample) { sample.position = Pointf<World>(1, kInfinity, 1); },
      [](Sample& sample) {
        sample.direction =
            math::Normalization<World, float>(Vectorf<World>(kNan, 0, 0))
                .direction;
      },
      [](Sample& sample) { sample.light = kNan; },
      [](Sample& sample) { sample.light = kInfinity; },
      [](Sample& sample) { sample.light = -1; },
      [](Sample& sample) { sample.density = 0; },
      [](Sample& sample) { sample.density = kNan; },
      [](Sample& sample) { sample.density = kInfinity; },
      [](Sample& sample) { sample.distance = Meters<float>(0); },
      [](Sample& sample) { sample.distance = Meters<float>(kNan); },
      [](Sample& sample) {
        sample.light = 1e30F;
        sample.density = 1e-30F;
      },
  };
  TrainedOnce trained = TrainOnce();
  for (std::size_t i = 0; i < breaks.size(); ++i) {
    std::vector<Sample> samples = LightFromAbove(1'000, 5);
    breaks[i](samples[3]);
    testing::internal::CaptureStdout();
    const auto result = trained.field.Train(samples);
    EXPECT_EQ(testing::internal::GetCapturedStdout(), "") << "case " << i;
    ASSERT_FALSE(result.has_value()) << "case " << i;
    EXPECT_EQ(result.error().code(), ErrorCode::kInvalidArgument)
        << "case " << i;
    EXPECT_NE(result.error().message().find("sample 3 "), std::string::npos)
        << result.error().message();
    EXPECT_EQ(trained.field.Export(), trained.bytes) << "case " << i;
  }
}

// Bounds that are empty, or that have a corner that is not finite, fail with
// kInvalidArgument. The empty box is the default one, whose least corner lies
// above its greatest. A box that is flat on one axis holds a floor: a field of
// it learns the light from above as a field of the cube does.
TEST(FieldTest, BoundsMustHoldSomething) {
  constexpr float kNan = std::numeric_limits<float>::quiet_NaN();
  constexpr float kInfinity = std::numeric_limits<float>::infinity();
  for (const Boxf<World>& bounds :
       {Boxf<World>(),
        Boxf<World>(Pointf<World>(0, 0, 0), Pointf<World>(kNan, 1, 1)),
        Boxf<World>(Pointf<World>(-kInfinity, 0, 0), Pointf<World>(1, 1, 1))}) {
    const auto field = Field::Create(bounds);
    ASSERT_FALSE(field.has_value());
    EXPECT_EQ(field.error().code(), ErrorCode::kInvalidArgument);
  }
  auto floor =
      Field::Create({Pointf<World>(0, 0, 0), Pointf<World>(10, 0, 10)});
  ASSERT_TRUE(floor.has_value()) << floor.error().message();
  std::vector<Sample> samples = LightFromAbove(20'000, 6);
  for (Sample& sample : samples) {
    sample.position =
        Pointf<World>(sample.position.x(), 0, sample.position.z());
  }
  ASSERT_TRUE(floor->Train(samples).has_value());
  const auto bytes = floor->Export();
  ASSERT_TRUE(bytes.has_value()) << bytes.error().message();
  const auto toward_light = Reader(*bytes).DensityOf(
      Pointf<World>(5, 0, 5), Directionf<World>::FromUnit({0, 0, 1}), 0.5F);
  ASSERT_TRUE(toward_light.has_value());
  EXPECT_GT(*toward_light, 10 * kUniformDensity);
}

}  // namespace
}  // namespace umbra::base::bridge::openpgl
