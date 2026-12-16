// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The uplift: how a color becomes a spectrum, at the wavelengths of a path
// (docs/adr/0007-spectral-rendering-from-acescg.md). Single-source, and never
// allocating (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Scenes are authored in colors, three numbers, and light is transported in
// spectra. Infinitely many spectra look like one color (metamers, see
// include/umbra/device/colorimetry.h), so one has to be chosen. It must give
// the color back under white light; as a reflectance it must lie within
// [0, 1] at every wavelength, or a surface would give back more light than it
// gets; and it should be smooth, since the spectra of paints, skin and leaves
// are. Jakob and Hanika found a family of them with three numbers, as many as
// a color has: a parabola bent into [0, 1] by a sigmoid,
//
//   ρ(λ) = S(c₂ t² + c₁ t + c₀),   S(x) = 1/2 + x / (2 √(1 + x²))
//
// where t runs from −1 to 1 over the visible range. S rises from 0 to 1
// without reaching either, so ρ is a reflectance whatever the coefficients.
// A parabola open upward reflects both ends of the range, a purple; one open
// downward a band in the middle, a green; a steep line one end, a red or a
// blue; and c₀ alone the same everywhere, a gray.
//
// The table. No formula gives the coefficients of a color. They are solved
// for as the build runs (src/spectrum/uplift_solver.h), over a grid of
// colors, and read back by interpolation. The grid is divided in three by the
// largest channel m of the color; within a part, its axes are m itself and
// the ratios of the two other channels to it, each within [0, 1]:
//
//   part      largest of r, g, b
//   i         the next channel (g after r, b after g, r after b) over m
//   j         the one after it, over m
//   k         m
//
// The coefficients change fast near 0 and near 1, where a spectrum must press
// against an end of [0, 1]. So the nodes crowd there: node n of N lies at the
// value v of u = n / (N − 1) with
//
//   v = 2u² for u < 1/2, 1 − 2 (1 − u)² from there
//
// whose inverse is a square root, and the interpolation is linear in u.
//
// Grays, the most common color of all, need no table: the constant spectrum
// is theirs exactly, S(c₀) = v for c₀ = (v − 1/2) / √(v (1 − v)).
//
// Which colors come back. ACEScg holds colors no surface can have: its green
// and blue primaries lie beyond the colors of single wavelengths, and a color
// cannot be both saturated and bright, since reflecting more means
// reflecting more wavelengths. About an eighth of the cube [0, 1]³ is such.
// For those the table holds the reflectance that looks closest, in CIE
// L*a*b*, whose distances follow what an eye tells apart. The color of every
// smooth reflectance, with coefficients up to 8, comes back within 0.01 of
// itself in each channel, 0.001 on average, and so do all those of Rec.709,
// in which most scenes are authored. What is lost is the interpolation's: a
// finer table loses less, and weighs more.
//
// The kinds. A color says how bright something is too, and each kind of
// quantity is bounded in its own way:
//
// - A reflectance lies within [0, 1]: the color is clamped to it, and
//   uplifted as it is.
// - An unbounded quantity, such as a medium's scattering coefficient per
//   meter, may be any number from 0: the color is divided by twice its
//   largest channel, uplifted, and the spectrum multiplied back. At a half,
//   every hue AP1 gives a surface is within reach of a smooth spectrum.
// - An illuminant, the light something emits, is an unbounded quantity times
//   the spectrum of white (include/umbra/spectrum/observer.h), so that a lamp
//   authored white emits daylight, and not the equal-energy spectrum no lamp
//   has.
//
// Each comes back as its color once reduced: an illuminant by itself, the two
// others times the white.
//
// Source:
// - Wenzel Jakob and Johannes Hanika, "A Low-Dimensional Function Space for
//   Efficient Spectral Upsampling", Computer Graphics Forum 38(2)
//   (Eurographics), 2019, doi:10.1111/cgf.13626; the sigmoid polynomials, the
//   grid by largest channel and the scale of the unbounded colors.

#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/device/color.h"
#include "umbra/math/scalar.h"
#include "umbra/spectrum/observer.h"
#include "umbra/spectrum/sampled_spectrum.h"
#include "umbra/spectrum/spectral_tables.h"
#include "umbra/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::spectrum {

// What a color measures, which decides how its spectrum is scaled.
enum class SpectralKind : std::uint8_t {
  // The fraction of light a surface reflects, within [0, 1].
  kReflectance,
  // A quantity from 0 up, such as a medium's scattering coefficient.
  kUnbounded,
  // Light emitted.
  kIlluminant,
};

// A reflectance at every wavelength, S(c₂ t² + c₁ t + c₀).
class SigmoidPolynomial {
 public:
  // That of `coefficients`, c₂, c₁ and c₀, each finite.
  UMBRA_HOST_DEVICE constexpr explicit SigmoidPolynomial(
      const Coefficients& coefficients)
      : coefficients_(coefficients) {}

  // The reflectance at `wavelength`, within [0, 1].
  UMBRA_HOST_DEVICE [[nodiscard]] float operator()(
      core::Nanometers<float> wavelength) const UMBRA_NONBLOCKING {
    const float across =
        (2.0F * ((wavelength - kShortestWavelength) / kVisibleRange)) - 1.0F;
    const auto& [square, linear, constant] = coefficients_;
    const float bent = (((square * across) + linear) * across) + constant;
    const float reflectance =
        0.5F + (bent / (2.0F * std::sqrt(1.0F + (bent * bent))));
    UMBRA_ENSURES(math::IsWithinUnit(reflectance),
                  "the sigmoid of a finite number lies within [0, 1]");
    return reflectance;
  }

 private:
  // c₂, c₁ and c₀.
  Coefficients coefficients_;
};

namespace uplift_internal {

// Where a value lies along an axis of the table: between a node and the next.
struct AxisPosition {
  std::size_t node;
  float fraction;
};

// The position of `value`, within [0, 1], along an axis: u times N − 1.
UMBRA_HOST_DEVICE [[nodiscard]] inline AxisPosition PositionOf(float value)
    UMBRA_NONBLOCKING {
  const float along = value < 0.5F ? std::sqrt(0.5F * value)
                                   : 1.0F - std::sqrt(0.5F * (1.0F - value));
  constexpr std::size_t kLastCell = kUpliftResolution - 2;
  const float position = along * static_cast<float>(kUpliftResolution - 1);
  const auto floor = static_cast<std::size_t>(position);
  const std::size_t node = floor < kLastCell ? floor : kLastCell;
  return {.node = node, .fraction = position - static_cast<float>(node)};
}

// The coefficients linear between `before` and `after`.
UMBRA_HOST_DEVICE [[nodiscard]] inline Coefficients Between(
    const Coefficients& before, const Coefficients& after,
    float fraction) UMBRA_NONBLOCKING {
  return {
      math::Lerp(std::get<0>(before), std::get<0>(after), fraction),
      math::Lerp(std::get<1>(before), std::get<1>(after), fraction),
      math::Lerp(std::get<2>(before), std::get<2>(after), fraction),
  };
}

// The gray of `value`, within [0, 1]: a constant, exact but for its ends,
// which the bound of c₀ reaches to float's last digit.
UMBRA_HOST_DEVICE [[nodiscard]] inline SigmoidPolynomial GrayOf(float value)
    UMBRA_NONBLOCKING {
  // S(±10⁴) is 1 or 0 to within 3·10⁻⁹.
  constexpr float kSteepest = 1e4F;
  const float spread = std::sqrt(value * (1.0F - value));
  const float constant = value - 0.5F;
  const bool bounded = std::fabs(constant) < kSteepest * spread;
  return SigmoidPolynomial({
      0.0F,
      0.0F,
      bounded ? constant / spread : std::copysign(kSteepest, constant),
  });
}

// `channel` within [0, 1]: a negative one, or a NaN, 0, and one above 1, 1. A
// scene may author any number, and what comes out indexes the table.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr float Clamped(float channel)
    UMBRA_NONBLOCKING {
  return channel > 0.0F ? math::Clamp(channel, 0.0F, 1.0F) : 0.0F;
}

// A color seen from its largest channel, as the table's parts are laid out.
struct LargestFirst {
  // The part: 0 when red is the largest, 1 green, 2 blue.
  std::size_t part;
  // The largest channel, then the two that follow it, in turn.
  float largest;
  float next;
  float after;
};

// `color`, its channels clamped, as LargestFirst.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr LargestFirst Ordered(
    const std::array<float, 3>& color) UMBRA_NONBLOCKING {
  const float red = Clamped(std::get<0>(color));
  const float green = Clamped(std::get<1>(color));
  const float blue = Clamped(std::get<2>(color));
  if (red >= green && red >= blue) {
    return {.part = 0, .largest = red, .next = green, .after = blue};
  }
  if (green >= blue) {
    return {.part = 1, .largest = green, .next = blue, .after = red};
  }
  return {.part = 2, .largest = blue, .next = red, .after = green};
}

}  // namespace uplift_internal

// The smooth reflectance that looks like `color` under white light, from
// `tables`; the closest there is when no surface looks so. `color` is linear
// RGB in ACEScg, and is clamped to [0, 1], a NaN to 0.
UMBRA_HOST_DEVICE [[nodiscard]] inline SigmoidPolynomial ReflectanceOf(
    const device::Color& color,
    const SpectralTables& tables) UMBRA_NONBLOCKING {
  using uplift_internal::Between;
  const uplift_internal::LargestFirst ordered =
      uplift_internal::Ordered(color.rgb);
  if (ordered.next == ordered.largest && ordered.after == ordered.largest) {
    return uplift_internal::GrayOf(ordered.largest);
  }
  const uplift_internal::AxisPosition next =
      uplift_internal::PositionOf(ordered.next / ordered.largest);
  const uplift_internal::AxisPosition after =
      uplift_internal::PositionOf(ordered.after / ordered.largest);
  const uplift_internal::AxisPosition largest =
      uplift_internal::PositionOf(ordered.largest);
  // The coefficients along the axis `next`, at the nodes `row` of `after` and
  // `layer` of `largest`, or the node past either.
  const auto along = [&](std::size_t row, std::size_t layer) {
    const std::size_t index =
        (((((ordered.part * kUpliftResolution) + largest.node + layer) *
           kUpliftResolution) +
          after.node + row) *
         kUpliftResolution) +
        next.node;
    const auto* const node = std::next(tables.polynomials.begin(),
                                       static_cast<std::ptrdiff_t>(index));
    return Between(*node, *std::next(node), next.fraction);
  };
  return SigmoidPolynomial(Between(
      Between(along(0, 0), along(1, 0), after.fraction),
      Between(along(0, 1), along(1, 1), after.fraction), largest.fraction));
}

// The spectrum of `color`, linear RGB in ACEScg, as a quantity of `kind`, at
// `wavelengths`, from `tables`. Never negative, and at most 1 for a
// reflectance; a negative channel, or a NaN, counts as 0. No channel of a
// color that is no reflectance is infinite.
UMBRA_HOST_DEVICE [[nodiscard]] inline SampledSpectrum Uplift(
    const device::Color& color, SpectralKind kind,
    const PathWavelengths& wavelengths,
    const SpectralTables& tables) UMBRA_NONBLOCKING {
  const auto at_wavelengths = [&](const SigmoidPolynomial& reflectance) {
    return SampledSpectrum({
        reflectance(std::get<0>(wavelengths.lanes)),
        reflectance(std::get<1>(wavelengths.lanes)),
        reflectance(std::get<2>(wavelengths.lanes)),
        reflectance(std::get<3>(wavelengths.lanes)),
    });
  };
  if (kind == SpectralKind::kReflectance) {
    return at_wavelengths(ReflectanceOf(color, tables));
  }
  const auto& [red, green, blue] = color.rgb;
  const float largest = std::fmax(red, std::fmax(green, blue));
  if (!(largest > 0.0F)) {
    return SampledSpectrum();
  }
  UMBRA_EXPECTS(math::IsFinite(largest),
                "no light is infinitely bright, nor any medium so dense");
  const device::Color half{.rgb = {
                               0.5F * (red / largest),
                               0.5F * (green / largest),
                               0.5F * (blue / largest),
                           }};
  const SampledSpectrum spectrum =
      (2.0F * largest) * at_wavelengths(ReflectanceOf(half, tables));
  return kind == SpectralKind::kIlluminant
             ? spectrum * WhiteAt(wavelengths, tables)
             : spectrum;
}

}  // namespace umbra::spectrum

UMBRA_ASSUME_NONNULL_END
