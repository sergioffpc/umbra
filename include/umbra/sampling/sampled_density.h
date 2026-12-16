// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The density of a sample as a strategy returns it: a density, or a delta,
// which is none. Single-source, and never allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md). This file owns what a
// delta is.
//
// Some strategies can draw one sample only: from a shaded point, a light of
// radius 0 is in one direction, a distant light of angle 0 shines along one,
// and a perfect mirror reflects into one. No set of directions, however
// small, holds less than the whole of the probability, so there is no
// density per unit solid angle. Written as a function it would be Dirac's
// delta distribution, 0 everywhere and infinite at one point, with integral
// 1. The light or the BSDF holds the same delta, and the two cancel in the
// estimator's quotient f/p, which leaves the contribution itself, divided
// by nothing.
//
// Nor does multiple importance sampling weigh it
// (include/umbra/sampling/mis_weight.h): any other strategy draws the one
// direction with probability 0, so the sample is the delta's alone and
// weighs 1.
//
// A delta written as a density, of 1 for instance, would compile in both
// places, and dim the light by a weight it must not have. So a
// SampledDensity does not give its density: it is visited, with what to do
// for a density and what to do for a delta, and leaving out either does not
// compile. A strategy is a delta for the four wavelengths of a path or for
// none, so the delta stands beside the four densities, not within them.

#pragma once

#include <concepts>
#include <cstdint>
#include <type_traits>

#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/sampling/density.h"
#include "umbra/sampling/spectral_density.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::sampling {

// What a strategy that can draw a single sample has instead of a density: it
// neither adds, compares nor divides.
struct Delta {};

// The density of a sample, the four of type `D` that the wavelengths of a
// path give it, or a delta.
template <typename D>
class SampledDensity {
 public:
  // Implicit, both, so that a strategy returns whichever it has.
  // NOLINTBEGIN(cppcoreguidelines-explicit-constructor): see above.
  // NOLINTBEGIN(misc-explicit-constructor): see above.
  // NOLINTBEGIN(google-explicit-constructor): see above.

  // The sample drawn with `density`, whose mean, the density it was drawn
  // with, is not 0.
  UMBRA_HOST_DEVICE constexpr SampledDensity(const SpectralDensity<D>& density)
      : density_(density) {
    static_assert(std::is_trivially_copyable_v<SampledDensity>);
    static_assert(sizeof(SampledDensity) ==
                  sizeof(SpectralDensity<D>) + sizeof(Kind));
    UMBRA_EXPECTS(density.Mean() > D(),
                  "a strategy draws no sample where its density is 0");
  }

  // The one sample its strategy can draw.
  UMBRA_HOST_DEVICE constexpr SampledDensity(Delta /*delta*/)
      : kind_(Kind::kDelta) {}

  // NOLINTEND(google-explicit-constructor)
  // NOLINTEND(misc-explicit-constructor)
  // NOLINTEND(cppcoreguidelines-explicit-constructor)

  // What `on_density` returns for the four densities, or `on_delta` for a
  // delta, of one type.
  template <typename OnDensity, typename OnDelta>
    requires std::invocable<const OnDensity&, const SpectralDensity<D>&> &&
             std::invocable<const OnDelta&, Delta> &&
             std::same_as<std::invoke_result_t<const OnDensity&,
                                               const SpectralDensity<D>&>,
                          std::invoke_result_t<const OnDelta&, Delta>>
  UMBRA_HOST_DEVICE
      [[nodiscard]] constexpr std::invoke_result_t<const OnDelta&, Delta>
      Visit(const OnDensity& on_density, const OnDelta& on_delta) const {
    return kind_ == Kind::kDelta ? on_delta(Delta{}) : on_density(density_);
  }

 private:
  // Which of the two it is, in as many bits as a float, so that nothing pads
  // it.
  // NOLINTNEXTLINE(performance-enum-size): its size is the point of it.
  enum class Kind : std::uint32_t {
    // density_ holds its densities.
    kDensity,
    // It is a delta, and density_ means nothing.
    kDelta,
  };

  // The four densities; 0 for a delta, which nothing reads.
  SpectralDensity<D> density_{D()};
  // See Kind.
  Kind kind_ = Kind::kDensity;
};

}  // namespace umbra::sampling

UMBRA_ASSUME_NONNULL_END
