// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The uplift: how a color becomes a spectrum, at the wavelengths of a path
// (docs/adr/0007-spectral-rendering-from-acescg.md). This file owns the uplift
// and the spectral kinds. The code is single-source, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// The problem. An artist gives a surface or a lamp a color: a red, a green and
// a blue. umbra follows light by its wavelengths, and has to know what the
// surface does at each of them. That is a spectrum
// (include/umbra/render/backend/spectrum/sampled_spectrum.h). The color does
// not say it. Very different spectra can look the same to an eye
// (include/umbra/base/colorimetry/colorimetry.h). Such spectra are called
// metamers, and each color has infinitely many. So the uplift has to choose
// one.
//
// What a good choice is. The chosen spectrum meets three conditions:
//
// 1. It gives the color back. A surface with this spectrum, seen under white
//    light, has the color that the artist set.
// 2. When it is a reflectance, the share of light that a surface sends back, it
//    lies from 0 to 1 at every wavelength. Otherwise the surface would send
//    back more light than it gets.
// 3. It is smooth, without sudden peaks. The spectra of paints, skin and leaves
//    are smooth.
//
// The shape. Jakob and Hanika found a family of curves that meets the second
// and the third condition always, and can meet the first. A curve of the family
// has three numbers to choose, as many as a color has. It is made in two steps:
//
// 1. Draw a parabola over the wavelengths, c₂ t² + c₁ t + c₀. The place t is −1
//    at 360 nm, 0 in the middle at 595 nm, and 1 at 830 nm. The numbers c₂, c₁
//    and c₀ are the coefficients. A parabola is smooth, but it has no bounds.
// 2. Pass each of its values through S, which bends any number into the range
//    from 0 to 1. S(0) is 1/2. S(1) is 0.85 and S(−1) is 0.15. S(10) is 0.9975,
//    and larger numbers come ever closer to 1 without reaching it. A curve with
//    this shape is called a sigmoid:
//
//   S(x)
//   1   │               ▂▄▅▆▆▇▇▇▇▇
//       │             ▂▇██████████
//   0.5 │            ▄████████████
//       │          ▁▆█████████████
//   0   │▁▁▁▁▁▂▂▃▄▆███████████████
//       └────────────┼────────────▶ x
//       −3.75        0         3.75
//
// The result is the reflectance ρ, a sigmoid polynomial:
//
//   ρ(λ) = S(c₂ t² + c₁ t + c₀),   S(x) = 1/2 + x / (2 √(1 + x²))
//
// The colors. The shape of the parabola sets the hue. These are the curves of
// three colors, over the wavelengths from 360 to 830 nm. Each drawing is as
// high as a reflectance of 1:
//
//   (0.4, 0.1, 0.4), a purple. The parabola opens upward, and both ends of the
//   range come back.
//   │██▇▇▇▆▄▂                  ▂▄▆▇▇▇███████████████
//   │█████████▆▄▃▂▂▂▂▂▂▂▂▂▂▃▄▅▇█████████████████████
//   └────────────────────────────────────────────────▶ λ
//
//   (0.1, 0.5, 0.1), a green. The parabola opens downward, and a band in the
//   middle comes back.
//   │              ▁▂▃▃▂
//   │         ▁▁▂▄▇██████▆▄▂▁▁
//   └────────────────────────────────────────────────▶ λ
//
//   (0.4, 0.2, 0.1), an orange. The curve is close to a rising line, and one
//   end comes back.
//   │                           ▁▂▃▄▅▅▆▆▆▇▇▇▇▇▇█████
//   │▁▁▁▁▁▁▁▁▁▂▂▂▂▂▂▂▂▃▃▃▄▄▅▅▆▇█████████████████████
//   └────────────────────────────────────────────────▶ λ
//
// A falling line gives a blue. With c₂ and c₁ at 0, the curve is flat, and
// gives a gray.
//
// The table. No formula leads from a color to its coefficients. They have to be
// searched for. So the build searches for them ahead of time, for a grid of
// colors (src/render/backend/spectrum/uplift_solver.h). A color of the grid is
// a node. As umbra renders, ReflectanceOf finds the nodes around a color, and
// mixes their coefficients.
//
// The grid has three parts. A color is in the first when red is its largest
// channel, in the second when green is, and in the third when blue is. Within a
// part, a color has three positions, each from 0 to 1. With m the largest
// channel:
//
//   axis    position                    for the orange (0.4, 0.2, 0.1)
//   i       the next channel over m     0.2 / 0.4 = 0.5
//   j       the one after it over m     0.1 / 0.4 = 0.25
//   k       m                           0.4
//
// "Next" goes from red to green, from green to blue, and from blue to red. The
// positions i and j hold the hue, and k holds how bright the color is.
//
// There are 32 nodes on each axis. The orange lies between two nodes on each of
// the three, so 2 × 2 × 2 = 8 nodes surround it. ReflectanceOf mixes the eight,
// and the nearer a node, the more it counts. That is linear interpolation, on
// three axes at once. The orange gets c₂ = 1.46, c₁ = 2.62 and c₀ = −0.33.
//
// The spacing of the nodes. The coefficients change fast near 0 and near 1,
// where the curve has to press against an end of its range. So the nodes lie
// closer together there. The first three are at 0, 0.002 and 0.008, and the
// middle two at 0.468 and 0.532. Node n of N lies at the value v, from
// u = n / (N − 1):
//
//   v = 2 u²              for u < 1/2
//   v = 1 − 2 (1 − u)²    from there on
//
// To find the place of a value, the code solves this for u, which takes a
// square root. It interpolates linearly in u.
//
// Grays. A gray needs no table. Its spectrum is flat, and one step gives the c₀
// that makes S(c₀) the gray's value v. Grays are the most common colors of all,
// and this makes them exact:
//
//   c₀ = (v − 1/2) / √(v (1 − v))
//
// Which colors come back. ACEScg can write down colors that no surface has, for
// two reasons:
//
// - Its green and its blue primary are purer than the purest light there is,
//   which is light of a single wavelength.
// - A color cannot be both strong and bright. A strong red sends back only red
//   wavelengths. To be brighter, a surface has to send back more wavelengths,
//   and its color pales.
//
// About an eighth of all the colors with channels from 0 to 1 are of this sort.
// For them, the table holds the reflectance that looks closest. How close two
// colors look is measured in CIE L*a*b*
// (src/render/backend/spectrum/uplift_solver.h).
//
// Every other color comes back nearly as it was. Take any smooth reflectance,
// with coefficients from −8 to 8. Its color comes back within 0.01 in each
// channel, and within 0.001 on average. So does every color of Rec.709, the
// space that most scenes are authored in. The small loss comes from the
// interpolation. A finer table loses less, and weighs more.
//
// The spectral kinds. Three numbers do not say what they measure. The same
// (4, 2, 1) makes sense for a lamp, and none for a paint. The spectral kind
// says what a color measures, and the caller of Uplift knows it:
//
// - A reflectance is a share, from 0 to 1. The uplift clamps the color to that
//   range, and takes its spectrum as it is.
// - An unbounded quantity may be any number from 0 up. One example is how much
//   a fog scatters light per meter. The curves above never pass 1, so the
//   uplift works on a smaller color, and scales the result back.
// - An illuminant is the light that something emits. It is uplifted as an
//   unbounded quantity, and then multiplied by the spectrum of white
//   (include/umbra/render/backend/spectrum/observer.h). So a lamp that an
//   artist made white emits daylight. Without the white, it would emit the same
//   amount at every wavelength, which no lamp does, and which looks faintly
//   pink.
//
// The smaller color has 1/2 as its largest channel. For example, (4, 2, 1) is
// divided by 8, twice its largest channel. The color (0.5, 0.25, 0.125) is
// uplifted, and the spectrum is multiplied by 8. One half leaves room above and
// below. There, a smooth reflectance reaches every hue that a surface can have
// in ACEScg.
//
// How each kind gives its color back differs. The spectrum of an illuminant is
// light, and an eye sees the color in it directly. The other two are not light,
// and show their color under white light.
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
  // A quantity from 0 up, with no upper limit, such as how much a medium
  // scatters light per meter.
  kUnbounded,
  // Light that something emits, such as a lamp.
  kIlluminant,
};

// A reflectance at every wavelength, S(c₂ t² + c₁ t + c₀): a parabola over the
// wavelengths, bent into the range from 0 to 1.
class SigmoidPolynomial {
 public:
  // The curve of `coefficients`, c₂, c₁ and c₀, each finite.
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

// The tag of the nodes along an axis of the table, from 0 to kUpliftResolution
// − 1.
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

// The position of `value`, within [0, 1], along an axis. It undoes the spacing
// of the nodes: it finds u from the value, and u times N − 1 is the position.
// For example, 0.5 has a u of 0.5 and a position of 15.5, halfway between the
// nodes 15 and 16.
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

// The coefficients at `fraction` of the way from `before` to `after`, each on
// the straight line between the two.
UMBRA_HOST_DEVICE [[nodiscard]] inline Coefficients Between(
    const Coefficients& before, const Coefficients& after,
    float fraction) UMBRA_NONBLOCKING {
  return {
      base::math::Lerp(std::get<0>(before), std::get<0>(after), fraction),
      base::math::Lerp(std::get<1>(before), std::get<1>(after), fraction),
      base::math::Lerp(std::get<2>(before), std::get<2>(after), fraction),
  };
}

// The gray of `value`, within [0, 1]: a flat spectrum. Black and white would
// need an infinite c₀. The code stops at a large one, whose reflectance rounds
// to 0 or to 1 as a float.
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

// `channel` brought into [0, 1]. A negative channel or a NaN becomes 0, and a
// channel above 1 becomes 1. A scene may author any number, and the result
// decides where the table is read, which must be inside it.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr float Clamped(float channel)
    UMBRA_NONBLOCKING {
  return channel > 0.0F ? base::math::Clamp(channel, 0.0F, 1.0F) : 0.0F;
}

// Which channel of a color is the largest. It names the part of the table that
// holds the color, and the parts follow in this order.
enum class LargestChannel : std::uint8_t {
  kRed,
  kGreen,
  kBlue,
};

// A color with its largest channel first, in the order that the axes of the
// table follow.
struct LargestFirst {
  // The part.
  LargestChannel part;
  // The largest channel, then the two after it. Red comes after blue.
  float largest;
  float next;
  float after;
};

// `color` with its channels brought into [0, 1], and the largest first. When
// two are equally large, the first of red, green and blue counts as the
// largest.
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
  // The eight nodes around the color form a box. This mixes the two nodes of
  // one of its edges, those that differ only in `next`. `row` is 0 or 1, for
  // the node of `after` below the color or the one above it. `layer` does the
  // same for `largest`.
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
// and at most 1 for a reflectance. A negative channel or a NaN counts as 0. The
// color of the other two kinds has no infinite channel.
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
