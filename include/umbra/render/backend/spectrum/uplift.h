// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The uplift: how a color becomes a spectrum, at the wavelengths of a path
// (docs/adr/0007-spectral-rendering-from-acescg.md). The code is
// single-source, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Scenes are authored in colors, three numbers each. Light is transported in
// spectra. Infinitely many spectra look like one color (metamers, see
// include/umbra/base/colorimetry/colorimetry.h). So the uplift has to choose
// one. The chosen spectrum meets three conditions:
//
// 1. It gives the color back under white light.
// 2. As a reflectance, it lies within [0, 1] at every wavelength. Otherwise a
//    surface would give back more light than it gets.
// 3. It is smooth, since the spectra of paints, skin and leaves are smooth.
//
// Jakob and Hanika found a family of such spectra with three numbers, as many
// as a color has. Each is a parabola, bent into [0, 1] by a sigmoid:
//
//   ρ(λ) = S(c₂ t² + c₁ t + c₀),   S(x) = 1/2 + x / (2 √(1 + x²))
//
// Here t runs from −1 to 1 over the visible range. S rises from 0 to 1, and
// reaches neither. So ρ is a reflectance, whatever the coefficients. The
// shapes give the hues:
//
// - A parabola open upward reflects both ends of the range: a purple.
// - A parabola open downward reflects a band in the middle: a green.
// - A steep line reflects one end: a red or a blue.
// - c₀ alone reflects the same everywhere: a gray.
//
// The table. No formula gives the coefficients of a color. The build solves
// for them over a grid of colors (src/render/backend/spectrum/uplift_solver.h).
// ReflectanceOf reads them back by interpolation. The largest channel m of the
// color divides the grid in three parts. Within a part, the axes are m itself
// and the ratios of the two other channels to m, each within [0, 1]:
//
//   part      largest of r, g, b
//   i         the next channel (g after r, b after g, r after b) over m
//   j         the one after it, over m
//   k         m
//
// The coefficients change fast near 0 and near 1. There a spectrum must press
// against an end of [0, 1]. So the nodes crowd there. Node n of N lies at the
// value v of u = n / (N − 1), with
//
//   v = 2u² for u < 1/2, 1 − 2 (1 − u)² from there
//
// The inverse of this map is a square root. The interpolation is linear in u.
//
// Grays, the most common colors of all, need no table. The constant spectrum
// gives a gray exactly: S(c₀) = v for c₀ = (v − 1/2) / √(v (1 − v)).
//
// Which colors come back. ACEScg holds colors that no surface can have, for
// two reasons:
//
// - Its green and blue primaries lie beyond the colors of single wavelengths.
// - A color cannot be both saturated and bright. Reflecting more light means
//   reflecting more wavelengths.
//
// About an eighth of the cube [0, 1]³ holds such colors. For those, the table
// holds the reflectance that looks closest in CIE L*a*b*. Distances in L*a*b*
// follow what an eye tells apart.
//
// Take any smooth reflectance, with coefficients up to 8. Its color comes back
// within 0.01 in each channel, and within 0.001 on average. So does every
// color of Rec.709, the space that most scenes are authored in. The loss comes
// from the interpolation. A finer table loses less, and weighs more.
//
// The kinds. A color also says how bright something is. Each kind of quantity
// is bounded in its own way:
//
// - A reflectance lies within [0, 1]. The uplift clamps the color to [0, 1],
//   and uplifts it as it is.
// - An unbounded quantity may be any number from 0. A medium's scattering
//   coefficient per meter is one. The uplift divides the color by twice its
//   largest channel, uplifts it, and multiplies the spectrum back. At a half,
//   a smooth spectrum reaches every hue that AP1 gives a surface.
// - An illuminant is the light that something emits. It is an unbounded
//   quantity times the spectrum of white
//   (include/umbra/render/backend/spectrum/observer.h). So a lamp authored
//   white emits daylight. It does not emit the equal-energy spectrum, which no
//   lamp has.
//
// Each kind comes back as its color once reduced. An illuminant comes back by
// itself. The other two come back times the white.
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

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/spectrum/observer.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::spectrum {

// What a color measures. The kind decides how the color's spectrum is
// scaled.
enum class SpectralKind : std::uint8_t {
  // The fraction of light that a surface reflects, within [0, 1].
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
      base::quantity::Nanometers<float> wavelength) const UMBRA_NONBLOCKING {
    const float across =
        (2.0F * ((wavelength - kShortestWavelength) / kVisibleRange)) - 1.0F;
    const auto& [square, linear, constant] = coefficients_;
    const float bent = (((square * across) + linear) * across) + constant;
    const float reflectance =
        0.5F + (bent / (2.0F * std::sqrt(1.0F + (bent * bent))));
    UMBRA_ENSURES(base::math::IsWithinUnit(reflectance),
                  "the sigmoid of a finite number lies within [0, 1]");
    return reflectance;
  }

 private:
  // c₂, c₁ and c₀.
  Coefficients coefficients_;
};

namespace uplift_internal {

// Is the tag of the nodes along an axis of the table, from 0 to
// kUpliftResolution − 1.
struct NodeTag {
  using Rep = std::uint32_t;
};

// A node's position along an axis of the table.
using NodeIndex = base::quantity::Index<NodeTag>;

// Where a value lies along an axis of the table: between a node and the
// next one.
struct AxisPosition {
  // The node before the value.
  NodeIndex node;
  // How far the value lies from that node toward the next, within [0, 1].
  float fraction = 0.0F;
};

// The position of `value`, within [0, 1], along an axis: u times N − 1.
UMBRA_HOST_DEVICE [[nodiscard]] inline AxisPosition PositionOf(float value)
    UMBRA_NONBLOCKING {
  const float along = value < 0.5F ? std::sqrt(0.5F * value)
                                   : 1.0F - std::sqrt(0.5F * (1.0F - value));
  constexpr auto kLastCell = static_cast<std::uint32_t>(kUpliftResolution - 2);
  const float position = along * static_cast<float>(kUpliftResolution - 1);
  const auto floor = static_cast<std::uint32_t>(position);
  const std::uint32_t node = floor < kLastCell ? floor : kLastCell;
  return {
      .node = NodeIndex(node),
      .fraction = position - static_cast<float>(node),
  };
}

// The coefficients linear between `before` and `after`.
UMBRA_HOST_DEVICE [[nodiscard]] inline Coefficients Between(
    const Coefficients& before, const Coefficients& after,
    float fraction) UMBRA_NONBLOCKING {
  return {
      base::math::Lerp(std::get<0>(before), std::get<0>(after), fraction),
      base::math::Lerp(std::get<1>(before), std::get<1>(after), fraction),
      base::math::Lerp(std::get<2>(before), std::get<2>(after), fraction),
  };
}

// The gray of `value`, within [0, 1]: a constant spectrum. It is exact except
// at the ends, where the bound of c₀ reaches them to float's last digit.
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

// `channel` clamped to [0, 1]. A negative channel or a NaN becomes 0, and a
// channel above 1 becomes 1. A scene may author any number, and the result
// indexes the table.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr float Clamped(float channel)
    UMBRA_NONBLOCKING {
  return channel > 0.0F ? base::math::Clamp(channel, 0.0F, 1.0F) : 0.0F;
}

// The channel of a color that is the largest: the part of the table that
// holds the color. The parts follow in this order.
enum class LargestChannel : std::uint8_t {
  kRed,
  kGreen,
  kBlue,
};

// A color seen from its largest channel, in the layout of the table's parts.
struct LargestFirst {
  // The part.
  LargestChannel part;
  // The largest channel, then the two channels that follow it, in turn.
  float largest;
  float next;
  float after;
};

// `color`, its channels clamped, as LargestFirst.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr LargestFirst Ordered(
    const base::colorimetry::Color& color) UMBRA_NONBLOCKING {
  const float red = Clamped(std::get<0>(color.rgb));
  const float green = Clamped(std::get<1>(color.rgb));
  const float blue = Clamped(std::get<2>(color.rgb));
  if (red >= green && red >= blue) {
    return {
        .part = LargestChannel::kRed,
        .largest = red,
        .next = green,
        .after = blue,
    };
  }
  if (green >= blue) {
    return {
        .part = LargestChannel::kGreen,
        .largest = green,
        .next = blue,
        .after = red,
    };
  }
  return {
      .part = LargestChannel::kBlue,
      .largest = blue,
      .next = red,
      .after = green,
  };
}

}  // namespace uplift_internal

// The smooth reflectance that looks like `color` under white light, from
// `tables`. When no surface looks like `color`, it is the closest one.
// `color` is linear RGB in ACEScg. It is clamped to [0, 1], and a NaN to 0.
UMBRA_HOST_DEVICE [[nodiscard]] inline SigmoidPolynomial ReflectanceOf(
    const base::colorimetry::Color& color,
    const SpectralTables& tables) UMBRA_NONBLOCKING {
  using uplift_internal::Between;
  const uplift_internal::LargestFirst ordered = uplift_internal::Ordered(color);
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
        (((((static_cast<std::size_t>(ordered.part) * kUpliftResolution) +
            largest.node.Position() + layer) *
           kUpliftResolution) +
          after.node.Position() + row) *
         kUpliftResolution) +
        next.node.Position();
    const auto* const node = std::next(tables.polynomials.begin(),
                                       static_cast<std::ptrdiff_t>(index));
    return Between(*node, *std::next(node), next.fraction);
  };
  return SigmoidPolynomial(Between(
      Between(along(0, 0), along(1, 0), after.fraction),
      Between(along(0, 1), along(1, 1), after.fraction), largest.fraction));
}

// The spectrum of `color` as a quantity of `kind`, at `wavelengths`, from
// `tables`. `color` is linear RGB in ACEScg. The spectrum is never negative,
// and at most 1 for a reflectance. A negative channel or a NaN counts as 0. A
// color that is not a reflectance has no infinite channel.
UMBRA_HOST_DEVICE [[nodiscard]] inline SampledSpectrum Uplift(
    const base::colorimetry::Color& color, SpectralKind kind,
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
    return {};
  }
  UMBRA_EXPECTS(base::math::IsFinite(largest),
                "no light is infinitely bright, nor any medium so dense");
  const base::colorimetry::Color half{
      .rgb =
          {
              0.5F * (red / largest),
              0.5F * (green / largest),
              0.5F * (blue / largest),
          },
  };
  const SampledSpectrum spectrum =
      (2.0F * largest) * at_wavelengths(ReflectanceOf(half, tables));
  return kind == SpectralKind::kIlluminant
             ? spectrum * WhiteAt(wavelengths, tables)
             : spectrum;
}

}  // namespace umbra::render::backend::spectrum

UMBRA_ASSUME_NONNULL_END
