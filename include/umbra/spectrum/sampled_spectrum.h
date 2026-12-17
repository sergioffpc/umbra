// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A quantity of light at the four wavelengths of a path
// (include/umbra/spectrum/wavelengths.h). A path holds two such quantities:
//
// - Its throughput: the fraction of light that its bounces let through.
// - Its radiance: the flux that a ray carries per unit projected area and
//   solid angle (see src/delegate/light.h).
//
// The code is single-source, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// A spectrum has infinitely many values, one per wavelength. A path knows
// four of them, each at a wavelength that the path drew. Four are enough,
// because light of one wavelength stays at that wavelength when it meets a
// surface. The surface reflects the light's spectrum times the surface's
// reflectance, wavelength by wavelength. So two sampled spectra of one path
// multiply and add lane by lane.
//
// A color does not work this way. Its three numbers are integrals over all
// wavelengths. The product of two colors only approximates the color of the
// product of two spectra.
//
// The four numbers mean nothing without the wavelengths they were taken at.
// The path holds those wavelengths once, beside the spectra.

#pragma once

#include <array>
#include <type_traits>

#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/sampling/spectral_density.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::spectrum {

// A value at each of a path's four wavelengths, in their order. Each value is
// 0 by default.
class SampledSpectrum {
 public:
  constexpr SampledSpectrum() = default;

  // `value` at every wavelength.
  UMBRA_HOST_DEVICE constexpr explicit SampledSpectrum(float value)
      : SampledSpectrum(std::array<float, sampling::kPathWavelengths>{
            value,
            value,
            value,
            value,
        }) {}

  // The value at each wavelength, in the path's order.
  UMBRA_HOST_DEVICE constexpr explicit SampledSpectrum(
      const std::array<float, sampling::kPathWavelengths>& lanes)
      : lanes_(lanes) {
    // The layout is the four floats, so a SIMD register loads them at once.
    static_assert(sizeof(SampledSpectrum) ==
                  sampling::kPathWavelengths * sizeof(float));
    static_assert(std::is_trivially_copyable_v<SampledSpectrum>);
  }

  // The value at each wavelength, in the path's order.
  UMBRA_HOST_DEVICE
  [[nodiscard]] constexpr const std::array<float, sampling::kPathWavelengths>&
  Lanes() const UMBRA_LIFETIMEBOUND {
    return lanes_;
  }

  // The sum at each wavelength: light that arrives by two ways.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr SampledSpectrum operator+(
      const SampledSpectrum& lhs, const SampledSpectrum& rhs) {
    return SampledSpectrum({
        std::get<0>(lhs.lanes_) + std::get<0>(rhs.lanes_),
        std::get<1>(lhs.lanes_) + std::get<1>(rhs.lanes_),
        std::get<2>(lhs.lanes_) + std::get<2>(rhs.lanes_),
        std::get<3>(lhs.lanes_) + std::get<3>(rhs.lanes_),
    });
  }

  // The product at each wavelength: light through a throughput.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr SampledSpectrum operator*(
      const SampledSpectrum& lhs, const SampledSpectrum& rhs) {
    return SampledSpectrum({
        std::get<0>(lhs.lanes_) * std::get<0>(rhs.lanes_),
        std::get<1>(lhs.lanes_) * std::get<1>(rhs.lanes_),
        std::get<2>(lhs.lanes_) * std::get<2>(rhs.lanes_),
        std::get<3>(lhs.lanes_) * std::get<3>(rhs.lanes_),
    });
  }

  // `spectrum`, `factor` times larger at every wavelength.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr SampledSpectrum operator*(
      float factor, const SampledSpectrum& spectrum) {
    return SampledSpectrum(factor) * spectrum;
  }

  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr bool operator==(
      const SampledSpectrum& lhs, const SampledSpectrum& rhs) = default;

 private:
  // One value per wavelength.
  std::array<float, sampling::kPathWavelengths> lanes_{};
};

}  // namespace umbra::spectrum

UMBRA_ASSUME_NONNULL_END
