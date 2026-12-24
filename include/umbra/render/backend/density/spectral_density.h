// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the four wavelengths of a path make of one sample: the density with
// which each of them would have drawn it, and the weight each one gets. This
// file owns why one sample has four densities.
//
// Four wavelengths, one path. Light is a mix of wavelengths. A path carries
// four of them, λ₀ to λ₃, along the same rays
// (docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md). So the costly
// work, finding what the rays hit, serves four wavelengths at once.
//
// The hero. Where a path goes on may depend on the wavelength. A colored
// surface may send blue light mostly one way, and red light mostly another way.
// But the four share one path, so only one of them can choose. That one is the
// hero, λ₀. The hero draws the sample X, such as the next direction, with its
// own density, and the other three take the same X
// (include/umbra/render/backend/spectrum/wavelengths.h draws the hero).
//
// The problem. An estimate divides what a sample brings by its density
// (include/umbra/render/backend/density/density.h). Dividing by the hero's
// density alone goes wrong for the other three. Say that the hero draws X with
// the density 0.01, and that another wavelength brings 1 through X. The
// quotient is 1/0.01 = 100, a firefly of one color: a speck far too bright. And
// what the hero never draws is missing from the others too.
//
// The solution. The hero is drawn at random, and any of the four was as likely
// to be the hero as another. So the draw of X is a mixture of four choices,
// each with the probability 1/4, and its density is the mean of the four:
//
//   p(X) = (1/4) Σₖ p(X | λₖ)
//
// Here p(X | λₖ) is the density with which λₖ draws X when it is the hero.
// Every wavelength divides by this mean, whichever one led. In the example, let
// the other three have the density 1. The mean is
// (0.01 + 1 + 1 + 1) / 4 = 0.7525, and the quotient is 1.33, not 100. The mean
// is large wherever any of the four draws often. A density of 0 does no harm
// either. The densities 0, 2, 4 and 2 have the mean 2, and the first wavelength
// divides by 2, not by 0.
//
// This is the balance heuristic of multiple importance sampling, over the four
// choices of the hero (Wilkie et al. 2014;
// include/umbra/render/backend/density/mis_weight.h). So a strategy always
// gives four densities. It repeats one number when the wavelength changes
// nothing.
//
// Its limit. The mean holds for one draw. A path makes several, all led by the
// same hero, and the density of them all is not the product of their means. So
// a path also carries a ratio for each wavelength
// (include/umbra/render/backend/density/hero_ratios.h).
//
// The code is single-source (include/umbra/base/core/single_source.h), and
// never allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Source:
// - Alexander Wilkie, Sehera Nawaz, Marc Droske, Andrea Weidlich and
//   Johannes Hanika, "Hero Wavelength Spectral Sampling", Computer Graphics
//   Forum 33(4) (Eurographics Symposium on Rendering), 2014,
//   doi:10.1111/cgf.12419.

#pragma once

#include <array>
#include <cstddef>
#include <limits>
#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/render/backend/density/density.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::density {

// How many wavelengths a path carries: four, as many floats as a SIMD register
// of the CPU, or a float4 of the GPU, holds.
inline constexpr std::size_t kPathWavelengths = 4;

namespace density_internal {

// Whether `T` is a density, of any measure.
template <typename T>
inline constexpr bool kIsDensity = false;
// See the primary template.
template <typename Measure>
inline constexpr bool kIsDensity<Density<Measure>> = true;

}  // namespace density_internal

// The densities, of the type `D`, that the four wavelengths of a path give
// one sample, in the order of the path's wavelengths.
template <typename D>
  requires density_internal::kIsDensity<D>
class SpectralDensity {
 public:
  // The four densities of a sampler that does not depend on wavelength:
  // `density`, repeated.
  UMBRA_HOST_DEVICE constexpr explicit SpectralDensity(D density)
      : SpectralDensity(std::array<D, kPathWavelengths>{
            density,
            density,
            density,
            density,
        }) {}

  // The density of each wavelength, in order.
  UMBRA_HOST_DEVICE constexpr explicit SpectralDensity(
      const std::array<D, kPathWavelengths>& lanes)
      : lanes_(lanes) {
    // Laid out as its floats, so that a SIMD register loads the four.
    static_assert(sizeof(SpectralDensity) == kPathWavelengths * sizeof(float));
    static_assert(std::is_trivially_copyable_v<SpectralDensity>);
  }

  // The density of each wavelength, in order.
  UMBRA_HOST_DEVICE
  [[nodiscard]] constexpr const std::array<D, kPathWavelengths>& Lanes() const
      UMBRA_LIFETIMEBOUND {
    return lanes_;
  }

  // The density the sample was drawn with, whichever wavelength led: the mean
  // of the four. Every wavelength divides its contribution by it.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr D Mean() const UMBRA_NONBLOCKING {
    const D sum = std::get<0>(lanes_) + std::get<1>(lanes_) +
                  std::get<2>(lanes_) + std::get<3>(lanes_);
    return D(sum.Value() / static_cast<float>(kPathWavelengths));
  }

 private:
  // One density per wavelength.
  std::array<D, kPathWavelengths> lanes_;
};

// A weight per wavelength of a path. Each weight has no unit, is finite and not
// negative, and multiplies the throughput of its wavelength.
class SpectralWeight {
 public:
  // `weight` for every wavelength: 1, for a sample only its own strategy
  // can draw, such as a delta's
  // (include/umbra/render/backend/density/sampled_density.h).
  UMBRA_HOST_DEVICE constexpr explicit SpectralWeight(float weight)
      : SpectralWeight(std::array<float, kPathWavelengths>{
            weight,
            weight,
            weight,
            weight,
        }) {}

  // The weight of each wavelength, in order.
  UMBRA_HOST_DEVICE constexpr explicit SpectralWeight(
      const std::array<float, kPathWavelengths>& lanes)
      : lanes_(lanes) {
    // Laid out as its floats, so that a SIMD register loads the four.
    static_assert(sizeof(SpectralWeight) == kPathWavelengths * sizeof(float));
    static_assert(std::is_trivially_copyable_v<SpectralWeight>);
    UMBRA_EXPECTS(
        IsWeight(std::get<0>(lanes)) && IsWeight(std::get<1>(lanes)) &&
            IsWeight(std::get<2>(lanes)) && IsWeight(std::get<3>(lanes)),
        "a weight multiplies light, and is finite and never negative");
  }

  // The weight of each wavelength, in order.
  UMBRA_HOST_DEVICE
  [[nodiscard]] constexpr const std::array<float, kPathWavelengths>& Lanes()
      const UMBRA_LIFETIMEBOUND {
    return lanes_;
  }

 private:
  // Whether `number` may be a weight: neither negative, infinite nor NaN.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr bool IsWeight(float number) {
    return number >= 0.0F && number <= std::numeric_limits<float>::max();
  }

  // One weight per wavelength.
  std::array<float, kPathWavelengths> lanes_;
};

}  // namespace umbra::render::backend::density

UMBRA_ASSUME_NONNULL_END
