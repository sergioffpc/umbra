// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The ratios a path carries, one per wavelength. Each compares two densities:
// the one the path would have with that wavelength as its hero, and the one it
// has. The code is single-source, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md). This file owns the
// spectral multiple importance sampling of a whole path.
//
// Why a path needs them. A path carries four wavelengths λ₀ … λ₃. The hero, λ₀,
// draws every direction of the path
// (include/umbra/render/backend/density/spectral_density.h). Any of the four
// could have been the hero, each as likely as another. So the density of a
// whole path, of vertices X₁ … Xₙ, is the mean over the four:
//
//   p(X₁ … Xₙ) = (1/4) Σₖ p(X₁ | λₖ) · … · p(Xₙ | λₖ)
//
// That is the mean of products, not the product of the means. The two differ
// as soon as two vertices have densities that depend on the wavelength.
// Dividing each vertex by its own mean biases the image.
//
// What a path carries. The ratio of wavelength k is the product, over the
// vertices so far, of the density of λₖ over the density of the hero:
//
//   rₖ = Πᵥ p(Xᵥ | λₖ) / p(Xᵥ | λ₀)
//
// Then p(X₁ … Xₙ) = Πᵥ p(Xᵥ | λ₀) · (1/4) Σₖ rₖ. So a path divides its
// throughput by the hero's density, once at each vertex. It divides its light
// by the mean of the ratios. The ratios have no unit, so they multiply along a
// path. Densities never do (docs/adr/0068-densities-are-typed-by-their-
// measure.md). The hero's own ratio is always 1, so the mean is at least 1/4.
//
// Two strategies may draw the same sample at a vertex. Mix weighs each
// strategy's densities by the ratios of the path before the sample:
//
//   D̃(x) = (1/4) Σₖ rₖ p(x | λₖ)
//
// D̃ is the density of the whole path, per unit of the hero's density of the
// path before x. The balance heuristic compares the D̃ of the two strategies
// (include/umbra/render/backend/density/mis_weight.h). The light of the sample
// divides by the D̃ of the strategy that drew it.
//
// For example, a BSDF draws X₁ and then X₂, each with the densities
// (2, 1, 2, 1) for λ₀ … λ₃:
//
// - The density of the path is (1/4)(4 + 1 + 4 + 1) = 2.5.
// - The product of the means is 1.5 · 1.5 = 2.25. It makes the path 11% too
//   bright.
// - The ratios are r = (1, ½, 1, ½) after X₁, and (1, ¼, 1, ¼) after X₂. Their
//   mean is 0.625. With the hero's densities, 2 · 2 · 0.625 = 2.5.
//
// Sources:
// - Alexander Wilkie, Sehera Nawaz, Marc Droske, Andrea Weidlich and
//   Johannes Hanika, "Hero Wavelength Spectral Sampling", Computer Graphics
//   Forum 33(4) (Eurographics Symposium on Rendering), 2014,
//   doi:10.1111/cgf.12419. The density of a path is the mean of the four.
// - Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering",
//   4th edition, MIT Press, 2023, section 14.2.3: rescaled path probabilities,
//   carried per wavelength.

#pragma once

#include <array>
#include <cmath>
#include <limits>
#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/spectral_density.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::density {

// rₖ for the four wavelengths of a path, in the path's order. Each ratio is
// finite and not negative. The first ratio is the hero's, and is 1.
class HeroRatios {
 public:
  // The ratios of a path that has drawn nothing yet: 1 for every wavelength.
  UMBRA_HOST_DEVICE constexpr HeroRatios() {
    // Laid out as its floats, so that a SIMD register loads the four.
    static_assert(sizeof(HeroRatios) == kPathWavelengths * sizeof(float));
    static_assert(std::is_trivially_copyable_v<HeroRatios>);
  }

  // The ratios once the hero has drawn a sample with the densities `drawn`.
  // Each ratio is multiplied by its wavelength's density over the hero's. The
  // hero drew the sample, so its density is above 0. A ratio too large for a
  // float stays the largest float. Its path then gives almost no light.
  template <typename D>
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr HeroRatios After(
      const SpectralDensity<D>& drawn) const UMBRA_NONBLOCKING {
    const float hero = std::get<0>(drawn.Lanes()).Value();
    UMBRA_EXPECTS(hero > 0.0F, "the hero draws no sample of density 0");
    const std::array<D, kPathWavelengths>& lanes = drawn.Lanes();
    const auto times = [hero](float ratio, D density) UMBRA_NONBLOCKING {
      return std::fmin(ratio * (density.Value() / hero),
                       std::numeric_limits<float>::max());
    };
    return HeroRatios({
        1.0F,
        times(std::get<1>(lanes_), std::get<1>(lanes)),
        times(std::get<2>(lanes_), std::get<2>(lanes)),
        times(std::get<3>(lanes_), std::get<3>(lanes)),
    });
  }

  // (1/4) Σₖ rₖ, at least 1/4.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr float Mean() const
      UMBRA_NONBLOCKING {
    return (std::get<0>(lanes_) + std::get<1>(lanes_) + std::get<2>(lanes_) +
            std::get<3>(lanes_)) /
           static_cast<float>(kPathWavelengths);
  }

  // D̃ of the file's description: (1/4) Σₖ rₖ pₖ, for the four densities
  // `density` of a sample. A wavelength whose ratio is 0 adds nothing. It adds
  // nothing even where its density is infinite.
  template <typename D>
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr D Mix(
      const SpectralDensity<D>& density) const UMBRA_NONBLOCKING {
    const auto& [first, second, third, fourth] = density.Lanes();
    const auto times = [](float ratio, D lane) UMBRA_NONBLOCKING {
      return ratio > 0.0F ? ratio * lane.Value() : 0.0F;
    };
    return D((times(std::get<0>(lanes_), first) +
              times(std::get<1>(lanes_), second) +
              times(std::get<2>(lanes_), third) +
              times(std::get<3>(lanes_), fourth)) /
             static_cast<float>(kPathWavelengths));
  }

  // rₖ of each wavelength, in order.
  UMBRA_HOST_DEVICE
  [[nodiscard]] constexpr const std::array<float, kPathWavelengths>& Lanes()
      const UMBRA_LIFETIMEBOUND {
    return lanes_;
  }

 private:
  // The ratios `lanes`, in order.
  UMBRA_HOST_DEVICE constexpr explicit HeroRatios(
      const std::array<float, kPathWavelengths>& lanes)
      : lanes_(lanes) {}

  // rₖ, one per wavelength.
  std::array<float, kPathWavelengths> lanes_{1.0F, 1.0F, 1.0F, 1.0F};
};

}  // namespace umbra::render::backend::density

UMBRA_ASSUME_NONNULL_END
