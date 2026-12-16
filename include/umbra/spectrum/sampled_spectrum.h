// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A quantity of light at the four wavelengths of a path
// (include/umbra/spectrum/wavelengths.h): what a path's throughput, the
// fraction of light its bounces let through, and its radiance, the flux a ray
// carries per unit projected area and solid angle (see
// src/delegate/light.h), are held in. Single-source, and never allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// A spectrum has infinitely many values, one per wavelength; a path knows
// four, each at a wavelength it drew. That is enough, because light of one
// wavelength stays at that wavelength as it meets a surface: what a surface
// reflects of it is its spectrum times the surface's reflectance, wavelength
// by wavelength. So two sampled spectra of one path multiply and add lane by
// lane, and neither does with a color, whose three numbers are integrals over
// all wavelengths: the product of two colors is only an approximation of the
// color of two spectra's product.
//
// The four numbers mean nothing without the wavelengths they were taken at,
// which the path holds once, beside them.

#pragma once

#include <array>
#include <type_traits>

#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/sampling/spectral_density.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::spectrum {

// A value at each of a path's four wavelengths, in their order; 0 at each by
// default.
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
    // Laid out as its floats, so that a SIMD register loads the four.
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
