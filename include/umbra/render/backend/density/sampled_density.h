// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a strategy says of a sample it drew: the density of the sample, or a
// delta, which says that it has none. This file owns what a delta is.
//
// The problem. A density says how thickly samples fall around a place, and an
// estimate divides by it (include/umbra/render/backend/density/density.h). But
// some strategies can draw one sample only. From a shaded point, a point light,
// of radius 0, lies in exactly one direction. A distant light of angle 0 shines
// along one direction, and a perfect mirror reflects into one. For these the
// density is no number. To see why, let a distant light shrink. It always draws
// its direction within the solid angle that it covers, so the probability is 1,
// and the density is 1 divided by the solid angle:
//
//   solid angle   0.01 sr    0.0001 sr    0 sr
//   density       100 /sr    10000 /sr    none: 1/0
//
// That case, one sample that holds the whole probability, is called a delta,
// after Dirac's delta distribution. This is what the density would be as a
// function: 0 everywhere, infinite at one point, and of integral 1.
//
// What to divide by. Let the shrinking light keep lighting a surface that faces
// it as strongly, with 1 lux. Then it has to look brighter as it shrinks:
// 100 nits over 0.01 sr, and 10000 nits over 0.0001 sr
// (include/umbra/render/frontend/delegate/light.h explains both units). The
// estimate divides that brightness by the density:
//
//   100 / 100 = 1        10000 / 10000 = 1
//
// The two grow together, and cancel. The same number is left at every size, and
// so at size 0. So the sample of a delta holds what is left after the two
// cancel, and is divided by no density. The same holds for a mirror. The
// narrower its reflection, the larger are both the share of light that it sends
// each way and the density, and they cancel too.
//
// No weight. Multiple importance sampling shares a sample between two
// strategies that could both have drawn it
// (include/umbra/render/backend/density/mis_weight.h). No other strategy draws
// exactly the one direction of a delta, since the probability of that is 0. So
// a delta's sample is not shared, and weighs 1.
//
// Why a type. Suppose a delta were written as a density with the number 1. The
// code that computes the weight would take it as any other density, and dim the
// light by a weight that it must not have. So a SampledDensity does not give
// out its density. Its caller calls Visit with two functions, what to do for a
// density and what to do for a delta, and leaving out either does not compile.
//
// A strategy is a delta for all four wavelengths of a path, or for none. So the
// delta stands beside the four densities, not within them.
//
// The code is single-source (include/umbra/base/core/single_source.h), and
// never allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).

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
