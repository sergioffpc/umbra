// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of whole paths (see
// include/umbra/render/backend/integrator/indirect_light.h). They build paths
// from the steps that a device takes at each vertex: UnoccludedLight,
// ContinuePath and LightMet. The scenes are simple enough to write here, and
// the right answer is known exactly.
//
// The integrating sphere. The scene is the inside of a hollow sphere of radius
// 1. Its wall shines everywhere with L_e, and is also matte, sending back a
// share ρ of the light that it receives. From any point of the wall, the rest
// of the wall looks the same. So the light L is the same everywhere. It is what
// the wall gives off, plus the share ρ of the L that arrives:
//
//   L = L_e + ρ L,   so   L = L_e / (1 − ρ)
//
// For ρ = 0.5, L is 2 L_e, and half of it comes from the bounces. A path never
// leaves the sphere, so it bounces until Russian roulette ends it. The wall is
// also the light. Next event estimation draws a point evenly on the wall, and a
// ray that the BSDF draws always meets the wall.
//
// Each test follows paths in three ways:
//
// - with both ways of finding a light, which share it
//   (include/umbra/render/backend/integrator/path_throughput.h);
// - with next event estimation alone, which counts the light it draws whole;
// - with the BSDF's rays alone, which count the light they meet whole.
//
// All three have to approach the same L.
//
// Densities that depend on the wavelength. The second test makes the hero
// ratios matter (include/umbra/render/backend/density/hero_ratios.h). Its BSDF
// draws a share aₖ of its directions evenly over the hemisphere, and the rest
// more thickly near the normal. The share depends on the wavelength, so the
// four densities differ at most vertices. The paths then approach L only when
// they carry their ratios. The test also follows paths that divide by the mean
// of the four densities at each vertex, and carry no ratios. Those miss L by
// far more than the noise.
//
// The tolerance. The test takes the difference between each path's light and L.
// The mean of the differences has to be 0, within five standard errors. The
// standard error is how far such a mean typically lies from the right one, and
// the test measures it from the samples themselves. Hoeffding's inequality
// (tests/render/backend/integrator/white_furnace.h) does not serve here. It
// needs a largest value of a sample, and a path that goes on for long may have
// any value.
//
// The white furnace. A white disk lies inside the sphere, whose wall shines
// with 1 and sends nothing back. Every point of the disk sees the wall in all
// directions above it. So the disk sends back exactly 1, and looks as bright as
// the wall (tests/render/backend/integrator/white_furnace.h). One sample is at
// most 2. Next event estimation and the BSDF's ray each add f cos θ divided by
// the sum of the two densities. That sum is at least the BSDF's density, which
// is f cos θ here, so each adds at most 1.

#include "umbra/render/backend/integrator/indirect_light.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <random>
#include <vector>

#include "field_lobes.h"
#include "seeded_uniforms.h"
#include "umbra/base/colorimetry/color.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/reach.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/uniform_number.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/spectral_density.h"
#include "umbra/render/backend/guiding/field_layout.h"
#include "umbra/render/backend/guiding/guiding_field.h"
#include "umbra/render/backend/integrator/direct_light.h"
#include "umbra/render/backend/integrator/guided_bsdf.h"
#include "umbra/render/backend/integrator/path_throughput.h"
#include "umbra/render/backend/light/light_sampling.h"
#include "umbra/render/backend/material/bsdf_sample.h"
#include "umbra/render/backend/material/lambert.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/wavelengths.h"
#include "white_furnace.h"

namespace umbra::render::backend::integrator {
namespace {

using Direction = base::math::Directionf<base::math::World>;
using Point = base::math::Pointf<base::math::World>;
using Vector = base::math::Vectorf<base::math::World>;
using Normal = base::math::Normalf<base::math::World>;
using Spectrum = spectrum::SampledSpectrum;
using Densities = density::SpectralDensity<DirectionDensity>;
using Lanes = std::array<float, 4>;

constexpr float kPi = std::numbers::pi_v<float>;

// The BSDF of a matte surface, which draws its directions in two ways. A share
// aₖ of them is spread evenly over the hemisphere, and the rest follows the
// cosine. The share depends on the wavelength, and the hero's share decides how
// a direction is drawn. The surface looks the same whatever the shares are.
class MixedLambert {
 public:
  // A matte surface of albedo `reflectance` that faces along `normal`. It draws
  // the share `uniform` of its directions evenly, at each wavelength.
  MixedLambert(const Spectrum& reflectance, const Normal& normal,
               const Lanes& uniform)
      : lambert_(reflectance, normal), uniform_(uniform) {}

  Spectrum operator()(const Direction& incoming,
                      const Direction& outgoing) const {
    return lambert_(incoming, outgoing);
  }

  [[nodiscard]] const Normal& normal() const { return lambert_.normal(); }

  [[nodiscard]] static constexpr bool HasDeltaLobe() { return false; }

  [[nodiscard]] Densities Density(const Direction& incoming,
                                  const Direction& outgoing) const {
    const float cosine = base::math::Cosine(normal(), incoming);
    if (!(cosine * base::math::Cosine(normal(), outgoing) > 0.0F)) {
      return Densities(DirectionDensity());
    }
    const auto lane = [&](float share) {
      return DirectionDensity(((1.0F - share) * std::fabs(cosine) / kPi) +
                              (share / (2.0F * kPi)));
    };
    return Densities(std::array{lane(uniform_.at(0)), lane(uniform_.at(1)),
                                lane(uniform_.at(2)), lane(uniform_.at(3))});
  }

  [[nodiscard]] std::optional<material::BsdfSample<base::math::World>> Sample(
      const Direction& outgoing,
      const base::math::Point2f<base::math::UnitSquare>& uniform) const {
    const float side =
        std::copysign(1.0F, base::math::Cosine(normal(), outgoing));
    const float share = uniform_.at(0);
    const bool even = uniform.x() < share;
    const float first =
        even ? uniform.x() / share : (uniform.x() - share) / (1.0F - share);
    // The height of the direction over the surface. It is spread evenly for
    // directions spread evenly over the hemisphere, and its square is for
    // directions that follow the cosine.
    const float height = even ? 1.0F - first : std::sqrt(1.0F - first);
    const float radius = std::sqrt(std::fmax(0.0F, 1.0F - (height * height)));
    const float angle = 2.0F * kPi * uniform.y();
    const Direction incoming = base::math::AboutAxis(
        side * normal().AsVector(),
        Vector(radius * std::cos(angle), radius * std::sin(angle), height));
    const Densities density = Density(incoming, outgoing);
    if (!(std::get<0>(density.Lanes()) > DirectionDensity())) {
      return std::nullopt;
    }
    return material::BsdfSample<base::math::World>{
        .incoming = incoming,
        .value = (*this)(incoming, outgoing),
        .cosine = std::fabs(base::math::Cosine(normal(), incoming)),
        .density = density,
    };
  }

 private:
  material::Lambert<base::math::World> lambert_;
  Lanes uniform_;
};

// `Bsdf` with each of its four densities replaced by their mean. Its ratios are
// then all 1. So a path divides by the mean at each vertex, as a path that
// carries no ratios would.
template <typename Bsdf>
class MeanDensities {
 public:
  explicit MeanDensities(const Bsdf& bsdf) : bsdf_(bsdf) {}

  Spectrum operator()(const Direction& incoming,
                      const Direction& outgoing) const {
    return bsdf_(incoming, outgoing);
  }

  [[nodiscard]] const Normal& normal() const { return bsdf_.normal(); }

  [[nodiscard]] Densities Density(const Direction& incoming,
                                  const Direction& outgoing) const {
    return Densities(bsdf_.Density(incoming, outgoing).Mean());
  }

  [[nodiscard]] std::optional<material::BsdfSample<base::math::World>> Sample(
      const Direction& outgoing,
      const base::math::Point2f<base::math::UnitSquare>& uniform) const {
    std::optional<material::BsdfSample<base::math::World>> sample =
        bsdf_.Sample(outgoing, uniform);
    if (sample.has_value()) {
      sample->density = Density(sample->incoming, outgoing);
    }
    return sample;
  }

 private:
  Bsdf bsdf_;
};

// `Bsdf` with a density of 0. So a light that next event estimation draws
// counts whole.
template <typename Bsdf>
class WithoutDensity {
 public:
  explicit WithoutDensity(const Bsdf& bsdf) : bsdf_(bsdf) {}

  Spectrum operator()(const Direction& incoming,
                      const Direction& outgoing) const {
    return bsdf_(incoming, outgoing);
  }

  [[nodiscard]] const Normal& normal() const { return bsdf_.normal(); }

  [[nodiscard]] static Densities Density(const Direction& /*incoming*/,
                                         const Direction& /*outgoing*/) {
    return Densities(DirectionDensity());
  }

 private:
  Bsdf bsdf_;
};

// Which ways of finding a light a path counts.
enum class Strategies : std::uint8_t {
  // Next event estimation and the BSDF's rays, which share each light.
  kBoth,
  // Next event estimation alone, which counts its lights whole.
  kLightsAlone,
  // The BSDF's rays alone, which count the lights they meet whole.
  kBsdfAlone,
};

// The sphere of radius 1 about the origin, whose inside emits `radiance`.
struct EmittingSphere {
  Spectrum radiance;

  // Where a ray from `from`, inside the sphere, along `direction` leaves
  // the sphere.
  [[nodiscard]] static Point Exit(const Point& from,
                                  const Direction& direction) {
    const Vector center = from - Point();
    const float along = base::math::Dot(center, direction.AsVector());
    const float rest = base::math::Dot(center, center) - 1.0F;
    const float distance =
        -along + std::sqrt(std::fmax(0.0F, (along * along) - rest));
    return from + (distance * direction.AsVector());
  }

  // The normal of the wall at `point`. It faces in.
  [[nodiscard]] static Normal Inward(const Point& point) {
    return Normal::Along(Point() - point);
  }

  // The density, per steradian seen from `from`, with which LightFrom draws the
  // point `on`.
  [[nodiscard]] static Densities DensityFrom(const Point& from,
                                             const Point& on) {
    return Densities(density::ToSolidAngle(
        density::AreaDensity<base::math::World>(1.0F / (4.0F * kPi)), from, on,
        Inward(on)));
  }

  // A point drawn uniformly over the wall by `uniform`, as a light sample
  // for `from`.
  [[nodiscard]] light::LightSample LightFrom(
      const Point& from,
      const base::math::Point2f<base::math::UnitSquare>& uniform) const {
    const float height = 1.0F - (2.0F * uniform.x());
    const float ring = std::sqrt(std::fmax(0.0F, 1.0F - (height * height)));
    const float angle = 2.0F * kPi * uniform.y();
    const Point on(ring * std::cos(angle), ring * std::sin(angle), height);
    return {
        .emitter = light::EmitterIndex(0),
        .point = on,
        .normal = Inward(on),
        .direction = base::math::Normalized(on - from).direction,
        .radiance = radiance,
        .density = DensityFrom(from, on),
    };
  }
};

// The vertex of a path at `point`, of normal `normal`, seen along `outgoing`.
PathVertex VertexAt(const Point& point, const Normal& normal,
                    const Direction& outgoing,
                    const spectrum::PathWavelengths& wavelengths,
                    const PathWeight& path) {
  return {
      .shaded =
          {
              .surface =
                  {
                      .point = point,
                      .normal = normal,
                      .front = base::math::OffSurface(point, normal,
                                                      base::math::Reach(point)),
                      .back = base::math::OffSurface(point, -normal,
                                                     base::math::Reach(point)),
                  },
              .outgoing = outgoing,
              .base_color = {},
              .time = {},
          },
      .wavelengths = wavelengths,
      .path = path,
  };
}

// The light that one path finds in `sphere`, from its vertex `vertex` on.
// `bsdf_at` makes the BSDF at each vertex. Each next vertex lies on the wall,
// which shines, and the path goes on from there all the same. The result
// leaves out the light that `vertex` itself gives off.
template <typename BsdfAt>
Spectrum FollowPath(const EmittingSphere& sphere, PathVertex vertex,
                    const BsdfAt& bsdf_at, Strategies strategies,
                    testing::SeededUniforms& uniforms) {
  Spectrum light;
  for (BounceCount bounces;; bounces += BounceCount(1)) {
    const auto bsdf = bsdf_at(vertex.shaded.surface.normal);
    const Point& point = vertex.shaded.surface.point;
    const light::LightSample drawn =
        sphere.LightFrom(point, uniforms.NextPair());
    if (strategies == Strategies::kBoth) {
      light = light +
              UnoccludedLight(vertex.path, bsdf, vertex.shaded.outgoing, drawn);
    } else if (strategies == Strategies::kLightsAlone) {
      light = light + UnoccludedLight(vertex.path, WithoutDensity(bsdf),
                                      vertex.shaded.outgoing, drawn);
    }
    const std::optional<Continuation> next = ContinuePath(
        vertex, bsdf,
        {.direction = uniforms.NextPair(), .roulette = uniforms.Next()},
        bounces);
    if (!next.has_value()) {
      return light;
    }
    const Point on = EmittingSphere::Exit(next->origin, next->direction);
    if (strategies != Strategies::kLightsAlone) {
      light = light + LightMet(next->bounce.path, next->bounce.scattering,
                               sphere.radiance,
                               strategies == Strategies::kBoth
                                   ? EmittingSphere::DensityFrom(point, on)
                                   : Densities(DirectionDensity()));
    }
    vertex = VertexAt(on, EmittingSphere::Inward(on), -next->direction,
                      vertex.wavelengths, next->bounce.path);
  }
}

// The mean of a list of samples, and its standard error: how far such a mean
// typically lies from the right one.
struct Estimate {
  double mean = 0.0;
  double error = 0.0;
};

// The mean and the standard error of `samples`.
Estimate EstimateOf(const std::vector<double>& samples) {
  double sum = 0.0;
  double squares = 0.0;
  for (const double sample : samples) {
    sum += sample;
    squares += sample * sample;
  }
  const auto count = static_cast<double>(samples.size());
  const double mean = sum / count;
  return {
      .mean = mean,
      .error = std::sqrt(((squares / count) - (mean * mean)) / count),
  };
}

// The albedo of the wall at `wavelength`: 0.3 at 360 nm to 0.7 at 830 nm.
float AlbedoAt(base::quantity::Nanometers<float> wavelength) {
  return 0.3F + (0.4F * (wavelength - spectrum::kShortestWavelength).Value() /
                 spectrum::kVisibleRange.Value());
}

// The share of the directions drawn evenly at `wavelength`. It is 0.95 below
// 595 nm, the middle of the visible range, and 0.05 above. So two of a path's
// wavelengths draw mostly evenly, and two mostly by the cosine.
float ShareAt(base::quantity::Nanometers<float> wavelength) {
  return wavelength.Value() < 595.0F ? 0.95F : 0.05F;
}

// The mean, over `paths` paths in the integrating sphere, of the light of each
// path minus the right answer, L_e / (1 − ρ). `make` gives the BSDF at a vertex
// from the albedo, the normal and the shares drawn evenly, at the path's
// wavelengths.
template <typename Make>
Estimate IntegratingSphere(Strategies strategies, const Make& make,
                           std::size_t paths) {
  const EmittingSphere sphere{.radiance = Spectrum(1.0F)};
  testing::SeededUniforms uniforms;
  std::vector<double> residuals;
  residuals.reserve(paths);
  for (std::size_t path = 0; path < paths; ++path) {
    const spectrum::PathWavelengths wavelengths =
        spectrum::SampleWavelengths(uniforms.Next());
    const auto& lanes = wavelengths.lanes;
    const Spectrum albedo(Lanes{AlbedoAt(lanes.at(0)), AlbedoAt(lanes.at(1)),
                                AlbedoAt(lanes.at(2)), AlbedoAt(lanes.at(3))});
    const Lanes shares{ShareAt(lanes.at(0)), ShareAt(lanes.at(1)),
                       ShareAt(lanes.at(2)), ShareAt(lanes.at(3))};
    // The camera, at the center, sees the wall's own light, then the path.
    const Point first(0.0F, 0.6F, 0.8F);
    const Spectrum light =
        sphere.radiance +
        FollowPath(
            sphere,
            VertexAt(first, EmittingSphere::Inward(first),
                     base::math::Normalized(Point() - first).direction,
                     wavelengths, PathWeight{}),
            [&](const Normal& normal) { return make(albedo, normal, shares); },
            strategies, uniforms);
    double residual = 0.0;
    for (std::size_t lane = 0; lane < 4; ++lane) {
      const double closed =
          1.0 / (1.0 - static_cast<double>(albedo.Lanes().at(lane)));
      residual += (static_cast<double>(light.Lanes().at(lane)) - closed) / 4.0;
    }
    residuals.push_back(residual);
  }
  return EstimateOf(residuals);
}

// How many standard errors the mean of the differences may lie from 0.
constexpr double kErrors = 5.0;

// The three ways each test renders the sphere.
constexpr std::array kAllStrategies = {
    Strategies::kBoth,
    Strategies::kLightsAlone,
    Strategies::kBsdfAlone,
};

// Paths approach the right answer, L_e / (1 − ρ), inside an integrating
// sphere. The case follows 100000 paths in each of the three ways, between
// matte walls.
TEST(IndirectLightTest, ConvergesInsideAnIntegratingSphere) {
  for (const Strategies strategies : kAllStrategies) {
    SCOPED_TRACE(static_cast<int>(strategies));
    const Estimate estimate = IntegratingSphere(
        strategies,
        [](const Spectrum& albedo, const Normal& normal, const Lanes&) {
          return material::Lambert<base::math::World>(albedo, normal);
        },
        100000);
    EXPECT_NEAR(estimate.mean, 0.0, kErrors * estimate.error);
  }
}

// Paths approach the right answer also where the densities depend on the
// wavelength. The case is MixedLambert, in each of the three ways. The same
// BSDF with the mean density misses the answer by more than twice the
// tolerance.
TEST(IndirectLightTest, StaysUnbiasedWhereTheDensitiesDependOnTheWavelength) {
  const auto mixed = [](const Spectrum& albedo, const Normal& normal,
                        const Lanes& shares) {
    return MixedLambert(albedo, normal, shares);
  };
  for (const Strategies strategies : kAllStrategies) {
    SCOPED_TRACE(static_cast<int>(strategies));
    const Estimate estimate = IntegratingSphere(strategies, mixed, 100000);
    EXPECT_NEAR(estimate.mean, 0.0, kErrors * estimate.error);
  }
  const Estimate means = IntegratingSphere(
      Strategies::kBsdfAlone,
      [&](const Spectrum& albedo, const Normal& normal, const Lanes& shares) {
        return MeanDensities(mixed(albedo, normal, shares));
      },
      400000);
  EXPECT_GT(std::fabs(means.mean), 2.0 * kErrors * means.error);
}

// A guided bounce approaches the right answer too, whatever the field says
// (include/umbra/render/backend/integrator/guided_bsdf.h). The BSDF is
// MixedLambert, so the hero ratios matter as well. Each case gives every
// vertex the same region, read in the world, and follows 100,000 paths in each
// of the three ways:
// - a narrow lobe, of κ 200, toward +Z. At most points of the wall it points
//   into the wall, or far from where the wall sends light. So the field is
//   wrong on purpose, and half its draws end the path;
// - a mix of four lobes, from the whole sphere to κ 50, in other directions.
TEST(IndirectLightTest, StaysUnbiasedWhenAFieldGuidesTheBounces) {
  const auto toward = [](float x, float y, float z) {
    return base::math::Normalized(Vector(x, y, z)).direction;
  };
  const std::array<std::vector<guiding::Lobe>, 2> fields = {
      std::vector{testing::LobeOf(toward(0.0F, 0.0F, 1.0F), 200.0F, 1.0F)},
      std::vector{
          testing::LobeOf(toward(0.0F, 0.0F, 1.0F), 0.0F, 0.1F),
          testing::LobeOf(toward(1.0F, 0.2F, 0.0F), 3.0F, 0.3F),
          testing::LobeOf(toward(-0.3F, 1.0F, -0.5F), 20.0F, 0.4F),
          testing::LobeOf(toward(0.2F, -0.4F, -1.0F), 50.0F, 0.2F),
      },
  };
  for (const std::vector<guiding::Lobe>& lobes : fields) {
    SCOPED_TRACE(lobes.size());
    for (const Strategies strategies : kAllStrategies) {
      SCOPED_TRACE(static_cast<int>(strategies));
      std::mt19937 generator(11);
      std::uniform_real_distribution<float> uniform(0.0F, 1.0F);
      const Estimate estimate = IntegratingSphere(
          strategies,
          [&](const Spectrum& albedo, const Normal& normal,
              const Lanes& shares) {
            return GuidedBsdf<MixedLambert>(
                MixedLambert(albedo, normal, shares),
                guiding::ChosenRegion(lobes, Point(), Point(),
                                      guiding::Parallax::kFixed),
                // The distribution may round a float up to 1, which no
                // uniform number is. It then counts as the largest float
                // below 1.
                base::quantity::UniformNumber(
                    std::fmin(uniform(generator),
                              base::quantity::kLargestUniformNumber.Value())));
          },
          100000);
      EXPECT_NEAR(estimate.mean, 0.0, kErrors * estimate.error);
    }
  }
}

// Russian roulette judges a guided bounce by the β that the material alone
// would give its direction (include/umbra/render/backend/integrator/
// guided_bsdf.h). The case is a matte surface of albedo 0.8, facing up, after
// two bounces, with β = 1. The field's one lobe, of κ 100, points straight up,
// and the field draws the direction. The mix's density there is about 8, so
// the path's β after the bounce is about 0.03. The material alone gives that
// direction β = 0.8, its albedo, so the path goes on with the chance 0.8, and
// its β is divided by 0.8. The roulette's number is 0.5: the path goes on.
TEST(IndirectLightTest, JudgesAGuidedBounceAsTheMaterialsOwn) {
  const Normal up = Normal::Along({0.0F, 0.0F, 1.0F});
  const Direction outgoing =
      base::math::Normalized(Vector(0.0F, 0.3F, 1.0F)).direction;
  const material::Lambert<base::math::World> matte(Spectrum(0.8F), up);
  const std::vector<guiding::Lobe> lobes = {testing::LobeOf(
      Direction::FromUnit(Vector(0.0F, 0.0F, 1.0F)), 100.0F, 1.0F)};
  const GuidedBsdf<material::Lambert<base::math::World>> guided(
      matte,
      guiding::ChosenRegion(lobes, Point(), Point(), guiding::Parallax::kFixed),
      base::quantity::UniformNumber(0.0F));
  const base::math::Point2f<base::math::UnitSquare> numbers(0.5F, 0.5F);
  const std::optional<material::BsdfSample<base::math::World>> drawn =
      guided.Sample(outgoing, numbers);
  ASSERT_TRUE(drawn.has_value());
  const float mixed = drawn->density.Visit(
      [](const Densities& densities) {
        return std::get<0>(densities.Lanes()).Value();
      },
      [](density::Delta /*delta*/) { return 0.0F; });
  ASSERT_GT(mixed, 4.0F);

  const std::optional<Continuation> next = ContinuePath(
      VertexAt(Point(), up, outgoing,
               spectrum::SampleWavelengths(base::quantity::UniformNumber(0.5F)),
               PathWeight{}),
      guided,
      {.direction = numbers, .roulette = base::quantity::UniformNumber(0.5F)},
      BounceCount(2));

  ASSERT_TRUE(next.has_value());
  const float expected = 0.8F / kPi * drawn->cosine / mixed / 0.8F;
  for (const float lane : next->bounce.path.throughput.Lanes()) {
    EXPECT_NEAR(lane, expected, 1e-5F * expected);
  }
}

// A white disk inside the shining sphere looks exactly as bright as the wall: a
// white furnace. The disk lies at the center, facing +Z, and the camera is 0.9
// above it. The camera ray of each pixel meets the disk at a point of a 6 × 6
// grid, 0.07 apart, and the path bounces once.
TEST(IndirectLightTest, IsAWhiteFurnace) {
  const EmittingSphere sphere{.radiance = Spectrum(1.0F)};
  const Normal up = Normal::Along({0.0F, 0.0F, 1.0F});
  constexpr std::uint32_t kSamples = 4096;
  constexpr int kSide = 6;
  testing::SeededUniforms uniforms;
  std::vector<float> pixels;
  for (int row = 0; row < kSide; ++row) {
    for (int column = 0; column < kSide; ++column) {
      const Point on(0.07F * static_cast<float>(column - (kSide / 2)),
                     0.07F * static_cast<float>(row - (kSide / 2)), 0.0F);
      const Direction outgoing =
          base::math::Normalized(Point(0.0F, 0.0F, 0.9F) - on).direction;
      std::array<double, 4> sums{};
      for (std::uint32_t sample = 0; sample < kSamples; ++sample) {
        const spectrum::PathWavelengths wavelengths =
            spectrum::SampleWavelengths(uniforms.Next());
        PathVertex vertex =
            VertexAt(on, up, outgoing, wavelengths, PathWeight{});
        const material::Lambert<base::math::World> white(Spectrum(1.0F), up);
        Spectrum light =
            UnoccludedLight(vertex.path, white, outgoing,
                            sphere.LightFrom(on, uniforms.NextPair()));
        const std::optional<Continuation> next = ContinuePath(
            vertex, white,
            {.direction = uniforms.NextPair(), .roulette = uniforms.Next()},
            BounceCount());
        if (next.has_value()) {
          const Point exit =
              EmittingSphere::Exit(next->origin, next->direction);
          light = light + LightMet(next->bounce.path, next->bounce.scattering,
                                   sphere.radiance,
                                   EmittingSphere::DensityFrom(on, exit));
        }
        for (std::size_t lane = 0; lane < 4; ++lane) {
          sums.at(lane) += static_cast<double>(light.Lanes().at(lane));
        }
      }
      for (const double sum : sums) {
        pixels.push_back(static_cast<float>(sum / kSamples));
      }
    }
  }
  const std::array<float, 4> radiance{1.0F, 1.0F, 1.0F, 1.0F};
  EXPECT_TRUE(testing::IsWhiteFurnace({
      .pixels = pixels,
      .radiance = radiance,
      .samples_per_pixel = kSamples,
      .largest_sample = 2.0,
  }));
}

}  // namespace
}  // namespace umbra::render::backend::integrator
