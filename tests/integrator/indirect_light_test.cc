// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of whole paths, built from the steps a device runs at each vertex (see
// include/umbra/integrator/indirect_light.h): UnoccludedLight, ContinuePath and
// LightMet. Each test follows paths through a scene whose geometry is simple
// enough to write here, and whose light has a closed form.
//
// The integrating sphere. The inside of a sphere of radius 1 emits L_e and
// reflects as a matte surface of albedo ρ. From any point of the inside, every
// other point is seen in proportion to its area. So the light is the same
// everywhere, and
//
//   L = L_e + ρ L,   so   L = L_e / (1 − ρ)
//
// With ρ = 0.5 that is 2 L_e: half of it comes from the bounces. Paths bounce
// until Russian roulette ends them. The sphere's wall is also the light: next
// event estimation draws a point uniformly on it, and a ray that the BSDF
// draws meets it.
//
// Each test renders the sphere three ways: both strategies weighed by MIS,
// lights alone, and the BSDF alone. All three must converge to L. A light
// alone counts the light it draws whole, and nothing that a ray meets; the
// BSDF alone counts the opposite.
//
// The BSDF of the second test draws with densities that depend on the
// wavelength: a share aₖ of its directions uniformly over the hemisphere, and
// the rest by the cosine. Its paths have many vertices whose densities differ
// between the wavelengths, so they converge to L only with the ratios of
// include/umbra/sampling/hero_ratios.h. The same BSDF with each density
// replaced by the mean of the four, which is what a path without the ratios
// divides by, misses L by far more than the noise.
//
// The tolerance. Each path gives one sample per wavelength. The test compares
// the mean of (sample − L) with 0, within five standard errors, which the
// samples themselves measure. A sample has no bound, since roulette may let a
// path go on for long, so no bound of Hoeffding's applies.
//
// The white furnace. A white disk, of albedo 1, lies inside the sphere, whose
// wall emits 1 and now reflects nothing. Every point of the disk sees the wall
// over its whole hemisphere, so it sends back exactly 1, as the wall does
// (tests/integrator/white_furnace.h). A sample is at most 2: next event
// estimation and the ray each add at most f cos θ L over their own density,
// which is 1.

#include "umbra/integrator/indirect_light.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <vector>

#include "seeded_uniforms.h"
#include "umbra/device/color.h"
#include "umbra/integrator/direct_light.h"
#include "umbra/integrator/path_throughput.h"
#include "umbra/light/light_sampling.h"
#include "umbra/material/bsdf_sample.h"
#include "umbra/material/lambert.h"
#include "umbra/math/direction.h"
#include "umbra/math/plane.h"
#include "umbra/math/reach.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"
#include "umbra/sampling/density.h"
#include "umbra/sampling/spectral_density.h"
#include "umbra/spectrum/sampled_spectrum.h"
#include "umbra/spectrum/wavelengths.h"
#include "white_furnace.h"

namespace umbra::integrator {
namespace {

using Direction = math::Directionf<math::World>;
using Point = math::Pointf<math::World>;
using Vector = math::Vectorf<math::World>;
using Normal = math::Normalf<math::World>;
using Spectrum = spectrum::SampledSpectrum;
using Densities = sampling::SpectralDensity<DirectionDensity>;
using Lanes = std::array<float, 4>;

constexpr float kPi = std::numbers::pi_v<float>;

// Lambert's BSDF, drawn by a mixture whose shares depend on the wavelength: aₖ
// of the directions uniform over the hemisphere, and 1 − aₖ by the cosine.
class MixedLambert {
 public:
  // `reflectance` and the shares `uniform` of each wavelength, about `normal`.
  MixedLambert(const Spectrum& reflectance, const Normal& normal,
               const Lanes& uniform)
      : lambert_(reflectance, normal), uniform_(uniform) {}

  Spectrum operator()(const Direction& incoming,
                      const Direction& outgoing) const {
    return lambert_(incoming, outgoing);
  }

  [[nodiscard]] const Normal& normal() const { return lambert_.normal(); }

  [[nodiscard]] Densities Density(const Direction& incoming,
                                  const Direction& outgoing) const {
    const float cosine = math::Cosine(normal(), incoming);
    if (!(cosine * math::Cosine(normal(), outgoing) > 0.0F)) {
      return Densities(DirectionDensity());
    }
    const auto lane = [&](float share) {
      return DirectionDensity(((1.0F - share) * std::fabs(cosine) / kPi) +
                              (share / (2.0F * kPi)));
    };
    return Densities(std::array{lane(uniform_.at(0)), lane(uniform_.at(1)),
                                lane(uniform_.at(2)), lane(uniform_.at(3))});
  }

  [[nodiscard]] std::optional<material::BsdfSample<math::World>> Sample(
      const Direction& outgoing,
      const math::Point2f<math::UnitSquare>& uniform) const {
    const float side = std::copysign(1.0F, math::Cosine(normal(), outgoing));
    const float share = uniform_.at(0);
    const bool even = uniform.x() < share;
    const float first =
        even ? uniform.x() / share : (uniform.x() - share) / (1.0F - share);
    // z uniform for the hemisphere, or z² for the cosine.
    const float height = even ? 1.0F - first : std::sqrt(1.0F - first);
    const float radius = std::sqrt(std::fmax(0.0F, 1.0F - (height * height)));
    const float angle = 2.0F * kPi * uniform.y();
    const Direction incoming = material::lambert_internal::AboutNormal(
        side * normal().AsVector(),
        Vector(radius * std::cos(angle), radius * std::sin(angle), height));
    const Densities density = Density(incoming, outgoing);
    if (!(std::get<0>(density.Lanes()) > DirectionDensity())) {
      return std::nullopt;
    }
    return material::BsdfSample<math::World>{
        .incoming = incoming,
        .value = (*this)(incoming, outgoing),
        .cosine = std::fabs(math::Cosine(normal(), incoming)),
        .density = density,
    };
  }

 private:
  material::Lambert<math::World> lambert_;
  Lanes uniform_;
};

// `Bsdf` with each density replaced by the mean of the four: what a path that
// carries no ratios divides by.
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

  [[nodiscard]] std::optional<material::BsdfSample<math::World>> Sample(
      const Direction& outgoing,
      const math::Point2f<math::UnitSquare>& uniform) const {
    std::optional<material::BsdfSample<math::World>> sample =
        bsdf_.Sample(outgoing, uniform);
    if (sample.has_value()) {
      sample->density = Density(sample->incoming, outgoing);
    }
    return sample;
  }

 private:
  Bsdf bsdf_;
};

// `Bsdf` as a light drawn alone sees it: of density 0, so that MIS gives the
// light its whole weight.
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
  kBoth,
  kLightsAlone,
  kBsdfAlone,
};

// The sphere of radius 1 about the origin, whose inside emits `radiance`.
struct EmittingSphere {
  Spectrum radiance;

  // Where a ray from `from`, inside, along `direction` leaves it.
  [[nodiscard]] static Point Exit(const Point& from,
                                  const Direction& direction) {
    const Vector center = from - Point();
    const float along = math::Dot(center, direction.AsVector());
    const float rest = math::Dot(center, center) - 1.0F;
    const float distance =
        -along + std::sqrt(std::fmax(0.0F, (along * along) - rest));
    return from + (distance * direction.AsVector());
  }

  // The normal at `point` of the wall, which faces in.
  [[nodiscard]] static Normal Inward(const Point& point) {
    return Normal::Along(Point() - point);
  }

  // The density, per steradian from `from`, with which LightFrom draws `on`.
  [[nodiscard]] static Densities DensityFrom(const Point& from,
                                             const Point& on) {
    return Densities(sampling::ToSolidAngle(
        sampling::AreaDensity<math::World>(1.0F / (4.0F * kPi)), from, on,
        Inward(on)));
  }

  // A point drawn uniformly over the wall at `uniform`, for `from`.
  [[nodiscard]] light::LightSample LightFrom(
      const Point& from, const math::Point2f<math::UnitSquare>& uniform) const {
    const float height = 1.0F - (2.0F * uniform.x());
    const float ring = std::sqrt(std::fmax(0.0F, 1.0F - (height * height)));
    const float angle = 2.0F * kPi * uniform.y();
    const Point on(ring * std::cos(angle), ring * std::sin(angle), height);
    return {
        .emitter = 0,
        .point = on,
        .normal = Inward(on),
        .direction = math::Normalized(on - from).direction,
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
              .surface = {.point = point,
                          .normal = normal,
                          .reach = math::Reach(point)},
              .outgoing = outgoing,
              .base_color = {},
              .time = 0.0F,
          },
      .wavelengths = wavelengths,
      .path = path,
  };
}

// The light one path gathers from its vertex `vertex` on, in `sphere`, through
// BSDFs that `bsdf_at` makes at each vertex. A vertex of the sphere's wall,
// which emits: its next vertex is on the wall too. `light` holds what the
// path gathered before.
template <typename BsdfAt>
Spectrum FollowPath(const EmittingSphere& sphere, PathVertex vertex,
                    const BsdfAt& bsdf_at, Strategies strategies,
                    testing::SeededUniforms& uniforms) {
  Spectrum light;
  for (std::uint32_t bounces = 0;; ++bounces) {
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

// The mean and the standard error of a list of samples.
struct Estimate {
  double mean = 0.0;
  double error = 0.0;
};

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
float AlbedoAt(core::Nanometers<float> wavelength) {
  return 0.3F + (0.4F * (wavelength - spectrum::kShortestWavelength).Value() /
                 spectrum::kVisibleRange.Value());
}

// The share of the directions drawn uniformly at `wavelength`: 0.95 below
// 595 nm and 0.05 above, so that two of a path's wavelengths draw mostly
// uniformly and two mostly by the cosine.
float ShareAt(core::Nanometers<float> wavelength) {
  return wavelength.Value() < 595.0F ? 0.95F : 0.05F;
}

// The mean over `paths` paths in the integrating sphere of each sample minus
// its closed form, with BSDFs that `make` gives for a vertex of the
// wavelengths `wavelengths` and albedo `albedo` about a normal.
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
                     math::Normalized(Point() - first).direction, wavelengths,
                     PathWeight{}),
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

// How many standard errors an unbiased mean may lie from 0.
constexpr double kErrors = 5.0;

constexpr std::array kAllStrategies = {
    Strategies::kBoth,
    Strategies::kLightsAlone,
    Strategies::kBsdfAlone,
};

TEST(IndirectLightTest, ConvergesInsideAnIntegratingSphere) {
  for (const Strategies strategies : kAllStrategies) {
    SCOPED_TRACE(static_cast<int>(strategies));
    const Estimate estimate = IntegratingSphere(
        strategies,
        [](const Spectrum& albedo, const Normal& normal, const Lanes&) {
          return material::Lambert<math::World>(albedo, normal);
        },
        100000);
    EXPECT_NEAR(estimate.mean, 0.0, kErrors * estimate.error);
  }
}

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

// The disk of radius 0.5 at the center, facing +Z, and the camera 0.9 above
// it. Each pixel's camera ray meets the disk at a point of a grid over it.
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
          math::Normalized(Point(0.0F, 0.0F, 0.9F) - on).direction;
      std::array<double, 4> sums{};
      for (std::uint32_t sample = 0; sample < kSamples; ++sample) {
        const spectrum::PathWavelengths wavelengths =
            spectrum::SampleWavelengths(uniforms.Next());
        PathVertex vertex =
            VertexAt(on, up, outgoing, wavelengths, PathWeight{});
        const material::Lambert<math::World> white(Spectrum(1.0F), up);
        Spectrum light =
            UnoccludedLight(vertex.path, white, outgoing,
                            sphere.LightFrom(on, uniforms.NextPair()));
        const std::optional<Continuation> next = ContinuePath(
            vertex, white,
            {.direction = uniforms.NextPair(), .roulette = uniforms.Next()}, 0);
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
}  // namespace umbra::integrator
