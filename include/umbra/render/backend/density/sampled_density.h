// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The density of a sample, as a strategy returns it: a density, or a delta,
// which has none. The code is single-source, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md). This file owns what a
// delta is.
//
// A delta is what a strategy has when it can draw one sample only. From a
// shaded point, a point light, of radius 0, lies in one direction. A distant
// light of angle 0 shines along one direction, and a perfect mirror reflects
// into one. Any set of directions that holds that direction, however small,
// holds the whole of the probability. So there is no density per unit solid
// angle. Written as a function, such a sample's density would be Dirac's delta
// distribution: 0 everywhere, infinite at one point, with integral 1.
//
// The light or the BSDF holds the same delta. In the estimator's quotient f/p,
// the delta in f and the delta in p cancel. That leaves the contribution
// itself, divided by nothing.
//
// Nor does multiple importance sampling weigh a delta
// (include/umbra/render/backend/density/mis_weight.h). Any other strategy draws
// the one direction with probability 0. So the sample is the delta's alone, and
// weighs 1.
//
// A delta written as a density, of 1 for instance, would compile both in the
// estimator's quotient and in the MIS weight. It would dim the light by a
// weight it must not have. So a SampledDensity does not give its density. A
// caller visits it, with what to do for a density and what to do for a delta. A
// call that leaves out either does not compile. A strategy is a delta for all
// four wavelengths of a path or for none. So the delta stands beside the four
// densities, not within them.

#pragma once

#include <concepts>
#include <cstdint>
#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/spectral_density.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::density {

// What a strategy that can draw a single sample has instead of a density. A
// delta neither adds, compares nor divides.
struct Delta {};

// The density of a sample: the four densities of type `D` that the wavelengths
// of a path give it, or a delta.
template <typename D>
class SampledDensity {
 public:
  // Both constructors are implicit, so that a strategy returns whichever it
  // has.
  // NOLINTBEGIN(cppcoreguidelines-explicit-constructor): see above.
  // NOLINTBEGIN(misc-explicit-constructor): see above.
  // NOLINTBEGIN(google-explicit-constructor): see above.

  // The sample drawn with `density`. The mean of `density`, the density the
  // sample was drawn with, is not 0.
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

  // What `on_density` returns for the four densities, or what `on_delta`
  // returns for a delta. Both return one type.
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
  // Which of the two cases the SampledDensity is. Kind takes as many bits as a
  // float, so that nothing pads the SampledDensity.
  // NOLINTNEXTLINE(performance-enum-size): its size is the point of it.
  enum class Kind : std::uint32_t {
    // density_ holds its densities.
    kDensity,
    // The SampledDensity is a delta, and density_ means nothing.
    kDelta,
  };

  // The four densities. They are 0 for a delta, and nothing reads them then.
  SpectralDensity<D> density_{D()};
  // See Kind.
  Kind kind_ = Kind::kDensity;
};

}  // namespace umbra::render::backend::density

UMBRA_ASSUME_NONNULL_END
