// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A quantity of light at the four wavelengths of a path. This file owns what a
// spectrum is. The code is single-source, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// A spectrum. Light is a mixture of wavelengths, and each wavelength has a
// color of its own (include/umbra/render/backend/spectrum/wavelengths.h). A
// spectrum says how much light the mixture holds at each wavelength. Drawn over
// the wavelengths, it is a curve. As an example, take a surface of the yellow
// (0.6, 0.5, 0.1) in ACEScg, and let light of 1 at every wavelength fall on it.
// This is the light that umbra has it send back:
//
//   1 ▲
//     │                   ▁▁▂▂▂▂▂▂▁▁
//     │      ▁▁▁▁▂▂▃▄▄▅▆▇████████████▇▆▅▄▃▃▂▂▁▁▁▁
//   0 └────────●──────────●───────────●───────────●───▶ λ
//      360     440        557.5       675         792.5 nm
//
// There is little blue on the left, and much green, yellow and orange in the
// middle. An eye that sees that mixture sees yellow.
//
// What a surface sends back at each wavelength, as a share of what falls on it,
// is a spectrum too. It is the surface's reflectance. The yellow surface has a
// reflectance of 0.57 at 557.5 nm, so it sends back 57 % of the light there,
// and 0.05 at 440 nm.
//
// The sampled spectrum. The curve has a value at each of infinitely many
// wavelengths. A path knows four of them, at the wavelengths that it drew, the
// four marks ● above. The four numbers are all that the path holds of the
// curve:
//
//   440 nm   557.5 nm   675 nm   792.5 nm
//   0.05     0.57       0.39     0.03
//
// Four numbers are enough to carry light through a scene. Light that meets a
// surface stays at its wavelength. So the surface multiplies the light at
// 440 nm by its reflectance at 440 nm, and asks nothing of the wavelengths
// around it. The same goes for the other three. Two sampled spectra of one path
// therefore multiply and add number by number. For example, light of 1, 2, 3
// and 4 that meets reflectances of 0.5, 0.25, 0 and 1 leaves with 0.5, 0.5, 0
// and 4.
//
// Why not a color. An RGB color also has three numbers, and it is tempting to
// multiply those. But each of the three sums up many wavelengths, and a sum
// forgets how the light was spread. Take two wavelengths, A and B:
//
//   - a light has 2 at A and 0 at B, which is 1 on average;
//   - a surface reflects 0 at A and 1 at B, which is 1/2 on average.
//
// The surface sends back nothing: 2 × 0 at A, and 0 × 1 at B. The product of
// the two averages says 1/2. So the product of two colors is only close to the
// color of the product, and umbra multiplies spectra.
//
// What a path holds. It holds two quantities of this type:
//
// - its throughput: the share of the light it finds that reaches the camera,
//   after every bounce in between
//   (include/umbra/render/backend/integrator/path_throughput.h);
// - its radiance: the light that one ray carries
//   (include/umbra/render/frontend/delegate/light.h).
//
// The four numbers mean nothing without the wavelengths they were taken at. The
// path holds those wavelengths once, beside the spectra, and not in each of
// them.

#pragma once

#include <array>
#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/render/backend/density/spectral_density.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::spectrum {

// A value at each of a path's four wavelengths, in their order. Each value is
// 0 by default.
class SampledSpectrum {
 public:
  constexpr SampledSpectrum() = default;

  // `value` at every wavelength.
  UMBRA_HOST_DEVICE constexpr explicit SampledSpectrum(float value)
      : SampledSpectrum(std::array<float, density::kPathWavelengths>{
            value,
            value,
            value,
            value,
        }) {}

  // The value at each wavelength, in the path's order.
  UMBRA_HOST_DEVICE constexpr explicit SampledSpectrum(
      const std::array<float, density::kPathWavelengths>& lanes)
      : lanes_(lanes) {
    // The layout is the four floats, so a SIMD register loads them at once.
    static_assert(sizeof(SampledSpectrum) ==
                  density::kPathWavelengths * sizeof(float));
    static_assert(std::is_trivially_copyable_v<SampledSpectrum>);
  }

  // The value at each wavelength, in the path's order.
  UMBRA_HOST_DEVICE
  [[nodiscard]] constexpr const std::array<float, density::kPathWavelengths>&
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

  // The product at each wavelength: light after a bounce that lets through a
  // share of it.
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
  std::array<float, density::kPathWavelengths> lanes_{};
};

}  // namespace umbra::render::backend::spectrum

UMBRA_ASSUME_NONNULL_END
