// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a path carries from one vertex to the next, and how each light it
// meets is weighed. This file owns the estimator of a whole path: its
// throughput, multiple importance sampling at each vertex, and Russian
// roulette. The code is single-source, on the hot path, and does not
// allocate (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// A path. The camera's ray meets a surface at x₁. The BSDF there draws a
// direction, and the ray along it meets x₂. The path goes on in the same way
// (include/umbra/render/backend/integrator/indirect_light.h). The light that
// reaches the camera along the path is the light that a vertex receives, times
// what every vertex before it passes on. The throughput β holds that product,
// per wavelength:
//
//   β = Πᵥ f(xᵥ) |cos θᵥ| / p(xᵥ | λ₀)
//
// Each factor divides by the density with which the hero wavelength λ₀ drew
// the vertex (include/umbra/render/backend/density/hero_ratios.h). A matte
// surface of albedo 0.5 passes on half of its light. After two bounces, β =
// 0.25.
//
// Two ways to find a light. At each vertex x the path tries both:
//
// 1. Next event estimation draws a point on a light, and joins it to x by a
//    shadow ray (include/umbra/render/backend/light/light_sampling.h).
// 2. The BSDF draws a direction for the path to go on. The ray along it may
//    meet a light.
//
// Both ways can find the same light. So multiple importance sampling (MIS)
// weighs the two estimates (include/umbra/render/backend/density/mis_weight.h).
// Let r be the ratios of the path's densities up to x, and D̃ the densities
// that the ratios mix. A light L found by either way adds
//
//   β f |cos θ| L / (D̃_light + D̃_bsdf)
//
// to the path. Where one way cannot find the light, its D̃ is 0, and the
// other way takes the whole. The camera's own ray is the only way to see a
// light directly, so it weighs 1. A delta, such as a mirror, also weighs 1.
// It divides by the mean of the ratios alone.
//
// Russian roulette. A path has no fixed number of bounces. A fixed number
// would leave out the light of the longer paths, and darken the image.
// Instead, after kBouncesBeforeRoulette bounces, a path goes on with a
// probability q. When it goes on, its throughput is divided by q. The
// estimate keeps its mean, whatever q is:
//
//   E = q · (β / q) + (1 − q) · 0 = β
//
// q follows what the path can still carry: the largest wavelength of β over
// the mean of the ratios, up to kMostSurvival. So a dim path ends soon, and
// a bright one rarely. With ratios of mean 1, a path of β = 0.2 goes on one
// time in five, with β = 1. At each bounce after the first
// kBouncesBeforeRoulette, a path ends with a probability of at least
// 1 − kMostSurvival.
//
// What reaches the film. Each light that a path adds is finite, not
// negative, and at most kMostLight. A sample beyond that bound gives no
// light. So no overflow and no NaN reaches the film.
//
// Sources:
// - Eric Veach and Leonidas J. Guibas, "Optimally Combining Sampling
//   Techniques for Monte Carlo Rendering", SIGGRAPH 1995,
//   doi:10.1145/218380.218498. It gives multiple importance sampling at each
//   vertex.
// - James Arvo and David Kirk, "Particle Transport and Image Synthesis",
//   Computer Graphics 24(4) (SIGGRAPH 1990), doi:10.1145/97880.97886. It
//   gives Russian roulette.
// - Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based
//   Rendering", 4th edition, MIT Press, 2023, sections 13.4 and 14.2.3. They
//   give a path tracer with MIS at each vertex, and its rescaled path
//   probabilities.

#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/index.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/hero_ratios.h"
#include "umbra/render/backend/density/mis_weight.h"
#include "umbra/render/backend/density/sampled_density.h"
#include "umbra/render/backend/density/spectral_density.h"
#include "umbra/render/backend/material/bsdf_sample.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator {

// The most light one sample may give, in nits. No scene comes near it. A pixel
// adds up its samples, so the bound leaves room for their sum in a float.
inline constexpr float kMostLight = 1e30F;

// Is the tag of a path's bounces: the surfaces it scattered from, after the
// camera.
struct BounceTag {
  using Rep = std::uint32_t;
};

// How many bounces a path made.
using BounceCount = base::quantity::Count<BounceTag>;

// The bounces a path makes before Russian roulette may end it. Fewer add
// noise, and more add time. The Cornell box (examples/cornell_box.usda)
// measures the cost as an image's noise times its time. That cost is least
// for 0 or 1. It grows by 5% for 2, and by 11% for 3. With 1, roulette never
// cuts the light that reaches a surface by way of one other surface.
inline constexpr BounceCount kBouncesBeforeRoulette(1);

// The highest probability with which roulette lets a path go on.
inline constexpr float kMostSurvival = 0.95F;

// A density of directions in the world, per steradian.
using DirectionDensity = density::SolidAngleDensity<base::math::World>;

// What a path carries from the camera to its current vertex.
struct PathWeight {
  // β, per wavelength: finite and not negative.
  spectrum::SampledSpectrum throughput{1.0F};
  // r, the ratios of the path's densities to the hero's.
  density::HeroRatios ratios;
};

// What the ray that leaves a vertex keeps, for the light it may meet.
struct Scattering {
  // The ratios of the path at the vertex the ray leaves.
  density::HeroRatios before;
  // The densities with which the BSDF drew the ray, or a delta. A camera ray
  // is a delta: nothing else draws it.
  density::SampledDensity<DirectionDensity> density{density::Delta{}};
};

// The ratios of a path after the vertex that drew the ray of `scattering`.
// They are the ratios before the vertex, times the BSDF's densities over the
// hero's. A delta leaves the ratios as they were. A path's ratios follow from
// its scattering, so a device may keep the scattering alone.
UMBRA_HOST_DEVICE [[nodiscard]] inline density::HeroRatios RatiosAfter(
    const Scattering& scattering) UMBRA_NONBLOCKING {
  return scattering.density.Visit(
      [&](const density::SpectralDensity<DirectionDensity>& drawn) {
        return scattering.before.After(drawn);
      },
      [&](density::Delta /*delta*/) { return scattering.before; });
}

// `lanes` as light. The light is black when any lane lies outside
// [0, kMostLight]. A NaN compares false, so it gives no light either.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum Bounded(
    const std::array<float, density::kPathWavelengths>& lanes)
    UMBRA_NONBLOCKING {
  const auto within = [](float lane) UMBRA_NONBLOCKING {
    return lane >= 0.0F && lane <= kMostLight;
  };
  const bool bounded = within(std::get<0>(lanes)) &&
                       within(std::get<1>(lanes)) &&
                       within(std::get<2>(lanes)) && within(std::get<3>(lanes));
  return bounded ? spectrum::SampledSpectrum(lanes)
                 : spectrum::SampledSpectrum();
}

// `light` over `density`, at each wavelength. `density` is above 0.
UMBRA_HOST_DEVICE
[[nodiscard]] inline std::array<float, density::kPathWavelengths> Over(
    const spectrum::SampledSpectrum& light,
    DirectionDensity density) UMBRA_NONBLOCKING {
  const auto& [first, second, third, fourth] = light.Lanes();
  return {first / density, second / density, third / density, fourth / density};
}

// What a light drawn by next event estimation adds to `path`. The
// parameters:
//
// - `carried` is f |cos θ| L at the vertex;
// - `light` is the density with which the light draws the direction;
// - `bsdf` is the density with which the BSDF draws it.
//
// Where `bsdf` is 0, the light alone counts the whole. The result is finite
// and not negative.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum LightSampled(
    const PathWeight& path, const spectrum::SampledSpectrum& carried,
    const density::SampledDensity<DirectionDensity>& light,
    const density::SpectralDensity<DirectionDensity>& bsdf) UMBRA_NONBLOCKING {
  const spectrum::SampledSpectrum weighed = path.throughput * carried;
  if (weighed == spectrum::SampledSpectrum()) {
    return {};
  }
  return Bounded(light.Visit(
      [&](const density::SpectralDensity<DirectionDensity>& drawn) {
        const DirectionDensity mixed = path.ratios.Mix(drawn);
        if (!(mixed > DirectionDensity())) {
          return std::array<float, density::kPathWavelengths>{};
        }
        const float weight =
            std::get<0>(density::MisWeight(drawn, bsdf, path.ratios).Lanes());
        return Over(weight * weighed, mixed);
      },
      // A delta's density cancels the light's own.
      [&](density::Delta /*delta*/) {
        return (1.0F / path.ratios.Mean() * weighed).Lanes();
      }));
}

// What a light of radiance `radiance` adds to `path`, when the ray of
// `scattering` meets it. `path` is the path after the vertex that drew the
// ray. `light` is the density with which next event estimation draws that
// point from the vertex (light::DensityOf). The result is finite and not
// negative.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum LightMet(
    const PathWeight& path, const Scattering& scattering,
    const spectrum::SampledSpectrum& radiance,
    const density::SpectralDensity<DirectionDensity>& light) UMBRA_NONBLOCKING {
  const spectrum::SampledSpectrum weighed = path.throughput * radiance;
  if (weighed == spectrum::SampledSpectrum()) {
    return {};
  }
  return Bounded(scattering.density.Visit(
      [&](const density::SpectralDensity<DirectionDensity>& drawn) {
        // β already divides by the hero's density. The rest of the MIS
        // denominator, over the hero's density, is a number without unit.
        const float hero = std::get<0>(drawn.Lanes()).Value();
        const float both = scattering.before.Mix(drawn).Value() +
                           scattering.before.Mix(light).Value();
        const float factor = base::math::IsFinite(both) ? hero / both : 0.0F;
        return (factor * weighed).Lanes();
      },
      [&](density::Delta /*delta*/) {
        return (1.0F / path.ratios.Mean() * weighed).Lanes();
      }));
}

// The path once it goes on along a direction that a BSDF drew at its vertex,
// and what the new ray keeps.
struct Bounce {
  PathWeight path;
  Scattering scattering;
};

// `path` carried through the vertex where the BSDF drew `sample`. The new β
// is β times f |cos θ| over the hero's density. The new ratios follow the
// vertex. The result is none where the new β is black, or leaves
// [0, kMostLight] at any wavelength.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::optional<Bounce> Scatter(
    const PathWeight& path,
    const material::BsdfSample<base::math::World>& sample) UMBRA_NONBLOCKING {
  const spectrum::SampledSpectrum passed =
      sample.cosine * (path.throughput * sample.value);
  const Bounce bounce = sample.density.Visit(
      [&](const density::SpectralDensity<DirectionDensity>& drawn) {
        const DirectionDensity hero = std::get<0>(drawn.Lanes());
        const Scattering scattering{.before = path.ratios, .density = drawn};
        return Bounce{
            .path =
                {
                    .throughput = spectrum::SampledSpectrum(Over(passed, hero)),
                    .ratios = RatiosAfter(scattering),
                },
            .scattering = scattering,
        };
      },
      // A delta's density cancels the BSDF's own.
      [&](density::Delta /*delta*/) {
        return Bounce{
            .path = {.throughput = passed, .ratios = path.ratios},
            .scattering = {.before = path.ratios, .density = density::Delta{}},
        };
      });
  const spectrum::SampledSpectrum carried =
      Bounded(bounce.path.throughput.Lanes());
  if (carried == spectrum::SampledSpectrum()) {
    return std::nullopt;
  }
  return bounce;
}

// Whether `path` goes on after `bounces` bounces, by Russian roulette at
// `uniform`, in [0, 1) (see the file's description). When the path goes on,
// the result is the path with its throughput divided by its probability to
// go on. Otherwise it is none.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::optional<PathWeight> Roulette(
    const PathWeight& path, BounceCount bounces,
    float uniform) UMBRA_NONBLOCKING {
  UMBRA_EXPECTS(base::math::IsWithinUnit(uniform),
                "the sampler's uniforms lie in [0, 1)");
  if (bounces < kBouncesBeforeRoulette) {
    return path;
  }
  const auto& [first, second, third, fourth] = path.throughput.Lanes();
  const float largest =
      std::fmax(std::fmax(first, second), std::fmax(third, fourth));
  const float survival = std::fmin(kMostSurvival, largest / path.ratios.Mean());
  if (!(uniform < survival)) {
    return std::nullopt;
  }
  return PathWeight{
      .throughput = 1.0F / survival * path.throughput,
      .ratios = path.ratios,
  };
}

}  // namespace umbra::render::backend::integrator

UMBRA_ASSUME_NONNULL_END
