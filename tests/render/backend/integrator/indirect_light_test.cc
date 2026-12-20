// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of whole paths (see
// include/umbra/render/backend/integrator/indirect_light.h). The paths are
// built from the steps a device runs at each vertex: UnoccludedLight,
// ContinuePath and LightMet. Each test follows paths through a scene simple
// enough to write here. The scene's light has a closed form.
//
// The integrating sphere. The inside of a sphere of radius 1 emits L_e. It
// reflects as a matte surface of albedo ρ. From any point of the inside,
// every other point is seen in proportion to its area. So the light is the
// same everywhere, and
//
//   L = L_e + ρ L,   so   L = L_e / (1 − ρ)
//
// With ρ = 0.5, L is 2 L_e: half of it comes from the bounces. Paths bounce
// until Russian roulette ends them. The sphere's wall is also the light. Next
// event estimation draws a point uniformly on the wall. A ray that the BSDF
// draws meets the wall.
//
// Each test renders the sphere three ways:
//
// - both strategies, weighed by MIS;
// - the lights alone, which count the light they draw whole, and nothing
//   that a ray meets;
// - the BSDF alone, which counts the opposite.
//
// All three must converge to L.
//
// The BSDF of the second test draws with densities that depend on the
// wavelength. It draws a share aₖ of its directions uniformly over the
// hemisphere, and the rest by the cosine. Many vertices of its paths have
// densities that differ between the wavelengths. So the paths converge to L
// only with the ratios of include/umbra/render/backend/density/hero_ratios.h. A
// path without the ratios divides by the mean of the four densities. The same
// BSDF with that mean misses L by far more than the noise.
//
// The tolerance. Each path gives one sample per wavelength. The test
// compares the mean of (sample − L) with 0, within five standard errors. The
// samples themselves measure the standard error. Roulette may let a path go
// on for long, so a sample has no bound. So no bound of Hoeffding's applies.
//
// The white furnace. A white disk, of albedo 1, lies inside the sphere. The
// wall emits 1 and now reflects nothing. Every point of the disk sees the
// wall over its whole hemisphere. So the disk sends back exactly 1, as the
// wall does (tests/render/backend/integrator/white_furnace.h). A sample is at
// most 2. Next event estimation and the ray each add at most f cos θ L over
// their own density, which is 1.

#include "umbra/render/backend/integrator/indirect_light.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <vector>

#include "seeded_uniforms.h"
#include "umbra/base/colorimetry/color.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/reach.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/spectral_density.h"
#include "umbra/render/backend/integrator/direct_light.h"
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

// Lambert's BSDF, drawn by a mixture whose shares depend on the wavelength.
// A share aₖ of the directions is uniform over the hemisphere, and 1 − aₖ
// follows the cosine. The hero's share decides how a direction is drawn.
class MixedLambert {
 public:
  // Lambert's BSDF of `reflectance` about `normal`, drawn with the uniform
  // share `uniform` at each wavelength.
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
    // z uniform for the hemisphere, or z² for the cosine.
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

// `Bsdf` with each density replaced by the mean of the four. A path that
// carries no ratios divides by that mean.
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

// `Bsdf` as a light drawn alone sees it. Its density is 0, so that MIS
// gives the light its whole weight.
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
  // Next event estimation and the BSDF's rays, weighed by MIS.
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

  // The density, per steradian from `from`, with which LightFrom draws `on`.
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
              .surface = {.point = point,
                          .normal = normal,
                          .reach = base::math::Reach(point)},
              .outgoing = outgoing,
              .base_color = {},
              .time = {},
          },
      .wavelengths = wavelengths,
      .path = path,
  };
}

// The light one path gathers in `sphere`, from its vertex `vertex` on.
// `bsdf_at` makes the BSDF at each vertex. Each next vertex lies on the
// sphere's wall, which emits. The result leaves out the light of `vertex`
// itself.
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

// The mean and the standard error of a list of samples.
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

// The share of the directions drawn uniformly at `wavelength`. It is 0.95
// below 595 nm and 0.05 above. So two of a path's wavelengths draw mostly
// uniformly, and two mostly by the cosine.
float ShareAt(base::quantity::Nanometers<float> wavelength) {
  return wavelength.Value() < 595.0F ? 0.95F : 0.05F;
}

// The mean, over `paths` paths in the integrating sphere, of each sample
// minus its closed form. `make` gives the BSDF at a vertex from the albedo,
// the normal and the uniform shares of the path's wavelengths.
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

// How many standard errors an unbiased mean may lie from 0.
constexpr double kErrors = 5.0;

// The three ways each test renders the sphere.
constexpr std::array kAllStrategies = {
    Strategies::kBoth,
    Strategies::kLightsAlone,
    Strategies::kBsdfAlone,
};

// Paths converge to the closed form L_e / (1 − ρ) inside an integrating
// sphere. Each of the three strategies renders 100000 paths through a
// Lambert wall.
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

// Paths stay unbiased where the densities depend on the wavelength. Each
// strategy converges with MixedLambert. The same BSDF with the mean density
// misses L by more than twice the tolerance.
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

// One bounce off a white disk inside the emitting sphere returns exactly 1:
// a white furnace. The disk lies at the center, facing +Z, and the camera
// is 0.9 above it. Each pixel's camera ray meets the disk at a point of a
// 6 × 6 grid, 0.07 apart.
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
