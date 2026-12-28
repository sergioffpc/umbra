// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a path carries from one surface to the next, and how much each light
// that it finds counts. A path is the chain of rays that goes from the camera
// from surface to surface, and a vertex is a surface that it meets
// (include/umbra/render/backend/integrator/indirect_light.h). This file owns
// the path throughput, how a path weighs its two ways of finding a light, and
// Russian roulette.
//
// The path throughput. A path that finds light at its third vertex cannot add
// that light whole. The light still has to go back by the second vertex and the
// first, and each surface keeps a part of it. The path throughput β is the
// share that is left when the light reaches the camera. It starts at 1. At each
// vertex, the path multiplies β by what that surface passes on:
//
//   at the camera                                β = 1
//   after a surface that sends back half         β = 1 · 0.5 = 0.5
//   after another one that sends back half       β = 0.5 · 0.5 = 0.25
//
// A light of 8 nits found next adds 8 · 0.25 = 2 nits to the pixel. A path
// carries four wavelengths, and a red wall passes on more of the red than of
// the blue. So β holds four numbers, one per wavelength.
//
// What a surface passes on. The BSDF f says how much of the light from a
// direction the surface sends toward the vertex before, and |cos θ| makes
// slanted light count less
// (include/umbra/render/backend/integrator/direct_light.h). The path goes on in
// one direction, drawn at random, which stands for all the others. So the
// result is divided by the density p of the direction: how thickly the draws
// fall around it (include/umbra/render/backend/density/density.h). For a matte
// surface that sends back half, and a direction 60° from the normal, f = 0.5/π,
// |cos θ| = 0.5 and p = 0.5/π. The surface passes on 0.5/π · 0.5 /
// (0.5/π) = 0.5. In symbols, over the vertices v so far, and per wavelength:
//
//   β = Πᵥ f(xᵥ) |cos θᵥ| / p(xᵥ | λ₀)
//
// Π multiplies one factor per vertex. λ₀ is the hero, the one of the four
// wavelengths that draws the directions. The other three would have drawn with
// other densities. So a path also carries four hero ratios r, which correct for
// that when it adds a light
// (include/umbra/render/backend/density/hero_ratios.h). Where all four
// wavelengths draw alike, as on a matte surface, each ratio is 1.
//
// Two ways to find a light. A path tries both at each vertex x:
//
//     next event estimation             the BSDF's ray
//
//         ━━●━━  light                      ━━●━━  light
//           │                                 ▲
//           │ a point drawn                   │ a direction drawn
//           │ on the light                    │ by the BSDF
//     ──────●──────                     ──────●──────
//           x                                 x
//
// 1. Next event estimation draws a point on a light, and a shadow ray asks
//    whether x sees it (include/umbra/render/backend/light/light_sampling.h).
//    It always lands on a light, however small the light is.
// 2. The BSDF draws the direction in which the path goes on, and the ray along
//    it may meet a light. It finds a small light seldom. But it does well where
//    the surface is glossy, and sends on light from few directions.
//
// The danger is to count a light twice, since both ways can find the same one.
// Multiple importance sampling (MIS) shares the light between the two
// (include/umbra/render/backend/density/mis_weight.h). Take one direction
// toward a light. The light draws it with density 3 per steradian, and the BSDF
// with density 1. Together, the draws of the two ways fall around it with
// density 4. So whichever way finds the light divides by 4, and not by its own
// density. If β f |cos θ| L is 8, with L the radiance of the light, each find
// adds 8 / 4 = 2. Four draws per steradian of 2 each make 8, so on average the
// light counts once. In symbols, each find adds
//
//   β f |cos θ| L / (D̃_light + D̃_bsdf)
//
// D̃ is the density of a way of drawing, averaged over the four wavelengths,
// each weighed by its ratio r (HeroRatios::Mix). Where every ratio is 1 and the
// four densities are alike, it is the density itself. Three cases need no
// sharing:
//
// - One way cannot find the light. Its D̃ is 0, and the other way takes the
//   whole.
// - The camera's own ray meets a light. No other way draws that ray, so the
//   light counts whole.
// - The light or the surface allows one direction alone, such as a point light
//   or a mirror. It has a delta instead of a density
//   (include/umbra/render/backend/density/sampled_density.h). The light counts
//   whole, divided by the mean of the ratios.
//
// Russian roulette. Light may go from surface to surface without end, and a
// path has to end somewhere. To end every path after a fixed number of bounces
// would leave out the light of the longer paths, and darken the image.
// Following each path until it carries almost nothing would waste time. So a
// path that carries little ends at random, and the paths that go on make up for
// it. For example, five paths each carry β = 0.2. Each one goes on with a
// chance of one in five:
//
//   ── β = 0.2 ──▶ ends
//   ── β = 0.2 ──▶ ends
//   ── β = 0.2 ──▶ goes on with β = 0.2 / 0.2 = 1 ──▶
//   ── β = 0.2 ──▶ ends
//   ── β = 0.2 ──▶ ends
//
// On average four of them end. The fifth goes on, and its β is divided by its
// chance. The five carried 5 · 0.2 = 1 together, and the one left carries 1. So
// the mean stays right, with a fifth of the rays to trace. That holds for any
// chance q above 0:
//
//   mean of β = q · (β / q) + (1 − q) · 0 = β
//
// The price is a little more noise. The chance q follows what the path can
// still carry: the largest of its four β, over the mean of its four ratios.
// Where every ratio is 1, as on matte surfaces, q is β itself, as in the
// example. It is never above kMostSurvival, so that no path goes on for ever,
// even among white walls. A path plays only once it has made
// kBouncesBeforeRoulette bounces.
//
// A bounce may draw its direction more often than its material would, as a
// guided bounce does where its guiding field points
// (include/umbra/render/backend/integrator/guided_bsdf.h). Its β is then
// divided by the larger density, and is small exactly where the bounce goes
// toward much light. Judged by that β, such a path would end most of the time,
// and the light it was sent toward would be lost again. So roulette judges it
// by the β that the material alone would give the same direction: its β times
// the density the bounce drew with, over the material's own density there.
//
// What reaches the film. A path never adds a light that is negative, is not a
// number, or is above kMostLight. Such a light counts as 0. So one faulty value
// cannot spoil a pixel.
//
// The code is single-source (include/umbra/base/core/single_source.h), on the
// hot path, and does not allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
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

// Marks a number as one of bounces (BounceCount). A path's bounces are the
// surfaces that it has gone on from since it left the camera.
struct BounceTag {
  using Rep = std::uint32_t;
};

// How many bounces a path made.
using BounceCount = base::quantity::Count<BounceTag>;

// The bounces a path makes before Russian roulette may end it. Fewer add
// noise, and more add time. The Cornell box (examples/cornell_box.usda)
// measures the cost as an image's noise times its time. That cost is least
// for 0 or 1. It grows by 5% for 2, and by 11% for 3. With 1, every path that
// can go on reaches a second surface. So roulette never cuts the light that
// reaches a surface by way of one other surface.
inline constexpr BounceCount kBouncesBeforeRoulette(1);

// The highest chance that roulette gives a path to go on. So a path that
// loses no light on its way still ends, at one bounce in 20 on average.
inline constexpr float kMostSurvival = 0.95F;

// How thickly the draws of a way of drawing fall around a direction in the
// world, per steradian (include/umbra/render/backend/density/density.h).
using DirectionDensity = density::SolidAngleDensity<base::math::World>;

// What a path carries from the camera to its current vertex. Its default is
// what a path carries as it leaves the camera: β and the ratios are 1.
struct PathWeight {
  // β, the path throughput, per wavelength: finite and not negative.
  spectrum::SampledSpectrum throughput{1.0F};
  // r, the hero ratios. Each says how likely its wavelength was to draw this
  // path, compared with the hero.
  density::HeroRatios ratios;
};

// How the ray that leaves a vertex was drawn. A light that the ray meets
// needs it, to share the light with next event estimation (LightMet).
struct Scattering {
  // The ratios of the path at the vertex the ray leaves.
  density::HeroRatios before;
  // The densities with which the BSDF drew the ray, or a delta. A camera ray
  // is a delta: nothing else draws it.
  density::SampledDensity<DirectionDensity> density{density::Delta{}};
};

// The hero ratios of a path after the vertex that drew the ray of
// `scattering`. Each ratio is the one before the vertex, times the density of
// its wavelength over the density of the hero. A delta draws alike for all
// four, so it leaves the ratios as they were. A device may keep a path's
// scattering alone, and get the ratios from it here.
UMBRA_HOST_DEVICE [[nodiscard]] inline density::HeroRatios RatiosAfter(
    const Scattering& scattering) UMBRA_NONBLOCKING {
  return scattering.density.Visit(
      [&](const density::SpectralDensity<DirectionDensity>& drawn) {
        return scattering.before.After(drawn);
      },
      [&](density::Delta /*delta*/) { return scattering.before; });
}

// `lanes`, one number per wavelength, as light. The light is black when any
// of the four lies outside [0, kMostLight]. A NaN fails both comparisons, so
// it gives no light either.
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

// `light` divided by `density`, at each wavelength. `density` is above 0.
UMBRA_HOST_DEVICE
[[nodiscard]] inline std::array<float, density::kPathWavelengths> Over(
    const spectrum::SampledSpectrum& light,
    DirectionDensity density) UMBRA_NONBLOCKING {
  const auto& [first, second, third, fourth] = light.Lanes();
  return {first / density, second / density, third / density, fourth / density};
}

// What a light that next event estimation drew adds to `path`, as the first
// of the two ways of the file's description. The parameters:
// - `carried` is f |cos θ| L at the vertex, the light that the surface sends
//   on;
// - `light` is the density with which next event estimation draws the
//   direction;
// - `bsdf` is the density with which the BSDF draws the same direction.
//
// Where `bsdf` is 0, next event estimation alone can find the light, and
// counts it whole. The result is finite and not negative.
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
      // A delta has no density to divide by. Only the ratios remain.
      [&](density::Delta /*delta*/) {
        return (1.0F / path.ratios.Mean() * weighed).Lanes();
      }));
}

// What a light that the path's own ray meets adds to `path`, as the second of
// the two ways of the file's description. The parameters:
// - `path` is the path after the vertex that drew the ray, so its β already
//   counts what that vertex passes on;
// - `scattering` says how the vertex drew the ray;
// - `radiance` is the radiance L of the light, toward the vertex;
// - `light` is the density with which next event estimation draws the same
//   direction from the vertex (light::DensityOf).
//
// The result is finite and not negative.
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
        // The light divides by the sum of the two densities. But β has already
        // been divided by the hero's density at the vertex. So the factor
        // multiplies by the hero's density again, and divides by the sum.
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

// A path after a bounce: what it carries once it goes on in the direction
// that a BSDF drew.
struct Bounce {
  // What the path carries along the new ray.
  PathWeight path;
  // How the new ray was drawn.
  Scattering scattering;
};

// `path` after it bounces at a vertex, in the direction `sample` that the BSDF
// drew there. The new β is the old one, times f |cos θ|, over the density with
// which the hero drew the direction. The result is none when the path has
// nothing more to carry: the new β is 0 at all four wavelengths, or leaves
// [0, kMostLight] at any of them.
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
      // A delta has no density to divide by, and leaves the ratios as they
      // were.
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

// Plays Russian roulette with `path`, after the `bounces` bounces before its
// vertex (see the file's description). `uniform` is a random number spread
// evenly over [0, 1). It lies below q in a share q of the cases, and then the
// path goes on. The result is the path that goes on, with its β divided by q,
// or none when the path ends. A path with fewer bounces than
// kBouncesBeforeRoulette goes on as it is.
//
// `drawn_over_own` is the density with which the last bounce drew its
// direction, over the density with which its material alone draws it: 1 when
// the material drew it alone. q is judged on β times it (see the file's
// description). It has no unit, and is above 0.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::optional<PathWeight> Roulette(
    const PathWeight& path, BounceCount bounces, float uniform,
    float drawn_over_own = 1.0F) UMBRA_NONBLOCKING {
  UMBRA_EXPECTS(base::math::IsWithinUnit(uniform),
                "the sampler's uniforms lie in [0, 1)");
  if (bounces < kBouncesBeforeRoulette) {
    return path;
  }
  const auto& [first, second, third, fourth] = path.throughput.Lanes();
  const float largest =
      std::fmax(std::fmax(first, second), std::fmax(third, fourth));
  const float survival =
      std::fmin(kMostSurvival, drawn_over_own * largest / path.ratios.Mean());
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
