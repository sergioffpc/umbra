// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a path carries from one vertex to the next, and how each light it meets
// is weighed. Single-source, on the hot path, without allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md). This file owns the
// estimator of a whole path: its throughput, multiple importance sampling at
// each vertex, and Russian roulette.
//
// A path. The camera's ray meets a surface at x₁. The BSDF there draws a
// direction, whose ray meets x₂, and so on (include/umbra/integrator/
// indirect_light.h). The light that reaches the camera along the path is the
// light a vertex receives, times what every vertex before it passes on. The
// throughput β holds that product, per wavelength:
//
//   β = Πᵥ f(xᵥ) |cos θᵥ| / p(xᵥ | λ₀)
//
// Each factor divides by the density with which the hero λ₀ drew the vertex
// (include/umbra/sampling/hero_ratios.h). A matte surface of albedo 0.5 passes
// on half of its light: after two bounces, β = 0.25.
//
// Two ways to find a light. At each vertex x the path tries both:
//
// 1. Next event estimation: a point drawn on a light, joined to x by a shadow
//    ray (include/umbra/light/light_sampling.h).
// 2. The ray the BSDF draws to go on, which may meet a light.
//
// Both can find the same light, so the two estimates are weighed by multiple
// importance sampling (include/umbra/sampling/mis_weight.h). With r the ratios
// of the path up to x, and D̃ the densities that the ratios mix, a light L
// found by either way adds
//
//   β f |cos θ| L / (D̃_light + D̃_bsdf)
//
// to the path. Where one way cannot find the light, its D̃ is 0, and the other
// takes the whole. The camera's own ray is the only way to see a light
// directly, so it weighs 1. A delta, such as a mirror, also weighs 1, and
// divides by the mean of the ratios alone.
//
// Russian roulette. A path has no fixed number of bounces, which would leave
// out the light of the longer paths and darken the image. After
// kBouncesBeforeRoulette bounces, a path goes on with a probability q, and its
// throughput is divided by q when it does. The estimate keeps its mean,
// whatever q is:
//
//   E = q · (β / q) + (1 − q) · 0 = β
//
// q follows what the path can still carry, β over the mean of the ratios, up
// to kMostSurvival. So a dim path ends soon, and a bright one rarely. A path
// of β = 0.2 goes on one time in five, with β = 1. Each path ends, with a
// probability of at least 1 − kMostSurvival at each bounce.
//
// What reaches the film. Each light a path adds is finite and not negative,
// and at most kMostLight. A sample beyond it gives no light, so no overflow
// and no NaN reaches the film.
//
// Sources:
// - Eric Veach and Leonidas J. Guibas, "Optimally Combining Sampling
//   Techniques for Monte Carlo Rendering", SIGGRAPH 1995,
//   doi:10.1145/218380.218498; multiple importance sampling at each vertex.
// - James Arvo and David Kirk, "Particle Transport and Image Synthesis",
//   Computer Graphics 24(4) (SIGGRAPH 1990), doi:10.1145/97880.97886;
//   Russian roulette.
// - Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering",
//   4th edition, MIT Press, 2023, sections 13.4 and 14.2.3: a path tracer
//   with MIS at each vertex, and its rescaled path probabilities.

#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/material/bsdf_sample.h"
#include "umbra/math/scalar.h"
#include "umbra/math/spaces.h"
#include "umbra/sampling/density.h"
#include "umbra/sampling/hero_ratios.h"
#include "umbra/sampling/mis_weight.h"
#include "umbra/sampling/sampled_density.h"
#include "umbra/sampling/spectral_density.h"
#include "umbra/spectrum/sampled_spectrum.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::integrator {

// The most light one sample may give, in nits. No scene comes near it. A pixel
// adds up its samples, so the bound leaves room for their sum in a float.
inline constexpr float kMostLight = 1e30F;

// The bounces a path makes before Russian roulette may end it. Fewer add
// noise, and more add time. On the Cornell box (examples/cornell_box.usda),
// the noise of an image times its time is least for 0 or 1, and grows by 5%
// for 2 and 11% for 3. With 1, the light that reaches a surface by way of
// one other is never cut.
inline constexpr std::uint32_t kBouncesBeforeRoulette = 1;

// The most probability with which roulette lets a path go on.
inline constexpr float kMostSurvival = 0.95F;

// A density of directions in the world, per steradian.
using DirectionDensity = sampling::SolidAngleDensity<math::World>;

// What a path carries from the camera to its current vertex.
struct PathWeight {
  // β, per wavelength: finite and not negative.
  spectrum::SampledSpectrum throughput{1.0F};
  // r, the ratios of the path's densities to the hero's.
  sampling::HeroRatios ratios;
};

// What the ray that leaves a vertex keeps, for the light it may meet.
struct Scattering {
  // The ratios of the path at the vertex the ray leaves.
  sampling::HeroRatios before;
  // The densities with which the BSDF drew the ray, or a delta. A camera ray is
  // a delta: nothing else draws it.
  sampling::SampledDensity<DirectionDensity> density{sampling::Delta{}};
};

// The ratios of a path after the vertex that drew the ray `scattering`
// describes: those before it, times the densities of the BSDF over the hero's.
// A delta leaves them as they were. A path's ratios follow from its
// scattering, so a device may keep the scattering alone.
UMBRA_HOST_DEVICE [[nodiscard]] inline sampling::HeroRatios RatiosAfter(
    const Scattering& scattering) UMBRA_NONBLOCKING {
  return scattering.density.Visit(
      [&](const sampling::SpectralDensity<DirectionDensity>& drawn) {
        return scattering.before.After(drawn);
      },
      [&](sampling::Delta /*delta*/) { return scattering.before; });
}

// `lanes` as light, or none where a lane is not within [0, kMostLight]. A NaN
// compares false, so it gives no light either.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum Bounded(
    const std::array<float, sampling::kPathWavelengths>& lanes)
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
[[nodiscard]] inline std::array<float, sampling::kPathWavelengths> Over(
    const spectrum::SampledSpectrum& light,
    DirectionDensity density) UMBRA_NONBLOCKING {
  const auto& [first, second, third, fourth] = light.Lanes();
  return {first / density, second / density, third / density, fourth / density};
}

// What a light drawn by next event estimation adds to `path`: `carried` is
// f |cos θ| L at the vertex, and `light` and `bsdf` the densities with which
// the light and the BSDF draw its direction. Light alone counts it whole where
// `bsdf` is 0. Finite and not negative.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum LightSampled(
    const PathWeight& path, const spectrum::SampledSpectrum& carried,
    const sampling::SampledDensity<DirectionDensity>& light,
    const sampling::SpectralDensity<DirectionDensity>& bsdf) UMBRA_NONBLOCKING {
  const spectrum::SampledSpectrum weighed = path.throughput * carried;
  if (weighed == spectrum::SampledSpectrum()) {
    return {};
  }
  return Bounded(light.Visit(
      [&](const sampling::SpectralDensity<DirectionDensity>& drawn) {
        const DirectionDensity mixed = path.ratios.Mix(drawn);
        if (!(mixed > DirectionDensity())) {
          return std::array<float, sampling::kPathWavelengths>{};
        }
        const float weight =
            std::get<0>(sampling::MisWeight(drawn, bsdf, path.ratios).Lanes());
        return Over(weight * weighed, mixed);
      },
      // A delta's density cancels the light's own.
      [&](sampling::Delta /*delta*/) {
        return (1.0F / path.ratios.Mean() * weighed).Lanes();
      }));
}

// What a light of radiance `radiance`, met by the ray that `scattering`
// describes, adds to `path`, the path after the vertex that drew the ray.
// `light` is the density with which next event estimation draws that point
// from the vertex (light::DensityOf). Finite and not negative.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum LightMet(
    const PathWeight& path, const Scattering& scattering,
    const spectrum::SampledSpectrum& radiance,
    const sampling::SpectralDensity<DirectionDensity>& light)
    UMBRA_NONBLOCKING {
  const spectrum::SampledSpectrum weighed = path.throughput * radiance;
  if (weighed == spectrum::SampledSpectrum()) {
    return {};
  }
  return Bounded(scattering.density.Visit(
      [&](const sampling::SpectralDensity<DirectionDensity>& drawn) {
        // β already divides by the hero's density. The rest of the MIS
        // denominator, over the hero's density, is a number without unit.
        const float hero = std::get<0>(drawn.Lanes()).Value();
        const float both = scattering.before.Mix(drawn).Value() +
                           scattering.before.Mix(light).Value();
        const float factor = math::IsFinite(both) ? hero / both : 0.0F;
        return (factor * weighed).Lanes();
      },
      [&](sampling::Delta /*delta*/) {
        return (1.0F / path.ratios.Mean() * weighed).Lanes();
      }));
}

// The path once it goes on along `sample`, a direction a BSDF drew at its
// vertex, and what the new ray keeps. None where the path carries nothing
// further.
struct Bounce {
  PathWeight path;
  Scattering scattering;
};

// `path` carried through the vertex where the BSDF drew `sample`: β times
// f |cos θ| over the hero's density, and the ratios after it. None where β
// becomes 0 at every wavelength, or leaves the floats.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::optional<Bounce> Scatter(
    const PathWeight& path,
    const material::BsdfSample<math::World>& sample) UMBRA_NONBLOCKING {
  const spectrum::SampledSpectrum passed =
      sample.cosine * (path.throughput * sample.value);
  const Bounce bounce = sample.density.Visit(
      [&](const sampling::SpectralDensity<DirectionDensity>& drawn) {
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
      [&](sampling::Delta /*delta*/) {
        return Bounce{
            .path = {.throughput = passed, .ratios = path.ratios},
            .scattering = {.before = path.ratios, .density = sampling::Delta{}},
        };
      });
  const spectrum::SampledSpectrum carried =
      Bounded(bounce.path.throughput.Lanes());
  if (carried == spectrum::SampledSpectrum()) {
    return std::nullopt;
  }
  return bounce;
}

// Whether `path`, after `bounces` bounces, goes on, by Russian roulette at
// `uniform`, within [0, 1] (see the file's description). The path, its
// throughput divided by its probability to go on, when it does.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::optional<PathWeight> Roulette(
    const PathWeight& path, std::uint32_t bounces,
    float uniform) UMBRA_NONBLOCKING {
  UMBRA_EXPECTS(math::IsWithinUnit(uniform),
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

}  // namespace umbra::integrator

UMBRA_ASSUME_NONNULL_END
