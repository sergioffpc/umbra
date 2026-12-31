// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The hero ratios that a path carries, one per wavelength. Each says how likely
// the path would have been with that wavelength as its hero, against how likely
// it was with the hero it has. This file owns how a whole path is divided by
// its density.
//
// The problem. A path carries four wavelengths, λ₀ to λ₃. One of them, the hero
// λ₀, draws every direction of the path. Any of the four was as likely to be
// the hero. So the density of a single draw is the mean of the four densities
// (include/umbra/render/backend/density/spectral_density.h). A path makes
// several draws, one at each surface point it meets, its vertices. It is
// tempting to divide by the mean at each of them. That is wrong, since the hero
// does not change along the path.
//
// An example. A path draws at two vertices, X₁ and X₂. At each of them, the
// four wavelengths have the densities 2, 1, 2 and 1. The whole path has:
//
//   hero          λ₀          λ₁          λ₂          λ₃
//   density       2·2 = 4     1·1 = 1     2·2 = 4     1·1 = 1
//
// The density of the path is the mean of these, (4 + 1 + 4 + 1) / 4 = 2.5. But
// the mean at each vertex is 1.5, and 1.5 · 1.5 = 2.25. That product also
// counts paths where λ₀ draws the first vertex and λ₁ the second, which never
// happen. Dividing by 2.25 in place of 2.5 makes the path 11% too bright, and
// more samples do not help. In general, the density of a path is the mean of
// the products:
//
//   p(X₁ … Xₙ) = (1/4) Σₖ p(X₁ | λₖ) · … · p(Xₙ | λₖ)
//
// The solution. A path keeps four running products, one per wavelength. It
// keeps them as ratios to the hero's product. At each vertex, the ratio of λₖ
// is multiplied by the density of λₖ there, over the density of the hero there:
//
//   rₖ = Πᵥ p(Xᵥ | λₖ) / p(Xᵥ | λ₀)
//
// Here v runs over the vertices so far. In the example, the ratios are
//
//   at the start      1    1     1    1
//   after X₁          1    1/2   1    1/2
//   after X₂          1    1/4   1    1/4
//
// The path then divides its light in two steps, and never needs the four
// products themselves:
//
// 1. At each vertex, it divides by the density of the hero. In the example that
//    is by 2 and by 2.
// 2. When it meets light, it divides that light by the mean of the ratios. In
//    the example that is (1 + 1/4 + 1 + 1/4) / 4 = 0.625.
//
// Together that is 2 · 2 · 0.625 = 2.5, the density of the path. In symbols,
//
//   p(X₁ … Xₙ) = Πᵥ p(Xᵥ | λ₀) · (1/4) Σₖ rₖ
//
// The ratios have no unit, so multiplying them along a path has a meaning. Two
// densities never multiply
// (docs/adr/0068-densities-are-typed-by-their-measure.md). The hero's own ratio
// is always 1, so the mean is at least 1/4, and dividing by it is safe.
//
// Two strategies. At a vertex, the light and the surface may each draw the same
// sample x, and multiple importance sampling compares their densities
// (include/umbra/render/backend/density/mis_weight.h). Each strategy has four
// densities for x. Those of a wavelength that would seldom have come this far
// must count less. So Mix multiplies each density by the ratio that its
// wavelength has before x, and takes the mean:
//
//   D̃(x) = (1/4) Σₖ rₖ p(x | λₖ)
//
// In the example, before X₂, that is (1·2 + 1/2·1 + 1·2 + 1/2·1) / 4 = 1.25.
// Times the hero's density at X₁, which is 2, it gives 2.5 again. So D̃ holds
// the density of the whole path, x included, up to the hero's densities that
// the path has already divided by. The light of the sample divides by the D̃ of
// the strategy that drew it.
//
// The code is single-source (include/umbra/base/core/single_source.h), and
// never allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).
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

  // The mean of the ratios, (1/4) Σₖ rₖ, by which a path divides the light it
  // meets. It is at least 1/4.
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
