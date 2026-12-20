// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the uplift (see include/umbra/render/backend/spectrum/uplift.h). The
// tests check two properties:
//
// - The spectrum of a color, seen under white, gives the color back. It is
//   within kUpliftError wherever a surface can have the color.
// - A reflectance lies within [0, 1], whatever color it is asked for. A
//   surface gives back no more light than it gets.
//
// The tests make a color that a surface can have from a smooth reflectance.
// So the color certainly has a reflectance. They also try the colors of
// Rec.709 as they are, since scenes are mostly authored in Rec.709.

#include "umbra/render/backend/spectrum/uplift.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>

#include "seeded_uniforms.h"
#include "umbra/base/colorimetry/color.h"
#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/spectrum/observer.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

namespace umbra::render::backend::spectrum {
namespace {

// The most that a channel moves by, as
// include/umbra/render/backend/spectrum/uplift.h states it.
constexpr float kUpliftError = 0.01F;
// The largest coefficient, in magnitude, of a smooth reflectance, as
// include/umbra/render/backend/spectrum/uplift.h states it.
constexpr float kSmooth = 8.0F;

// The spectral tables, initialized once for every test.
const SpectralTables& Tables() {
  static const std::unique_ptr<const SpectralTables> tables = [] {
    auto made = std::make_unique<SpectralTables>();
    InitializeSpectralTables(*made);
    return made;
  }();
  return *tables;
}

// The color of `light`, the mean of what paths see of it. `light` is callable
// as SampledSpectrum(const PathWavelengths&). The paths' heroes lie at the
// middles of equal parts of the visible range, one wavelength every 0.9 nm.
template <typename Light>
base::colorimetry::Color ColorOf(const Light& light) {
  constexpr int kPaths = 128;
  std::array<float, 3> mean{};
  for (int path = 0; path < kPaths; ++path) {
    const PathWavelengths wavelengths =
        SampleWavelengths((static_cast<float>(path) + 0.5F) / kPaths);
    const base::colorimetry::Xyz seen =
        ToXyz(light(wavelengths), wavelengths, Tables());
    for (std::size_t channel = 0; channel < mean.size(); ++channel) {
      mean.at(channel) += seen.xyz.at(channel) / kPaths;
    }
  }
  return base::colorimetry::ToAcescg({.xyz = mean});
}

// The color of the uplift of `color` as a quantity of `kind`. A quantity that
// is not light by itself is seen under white.
base::colorimetry::Color RoundTrip(const base::colorimetry::Color& color,
                                   SpectralKind kind) {
  return ColorOf([&](const PathWavelengths& wavelengths) {
    const SampledSpectrum spectrum = Uplift(color, kind, wavelengths, Tables());
    return kind == SpectralKind::kIlluminant
               ? spectrum
               : spectrum * WhiteAt(wavelengths, Tables());
  });
}

// The largest difference between a channel of `left` and the same channel of
// `right`.
float Difference(const base::colorimetry::Color& left,
                 const base::colorimetry::Color& right) {
  float most = 0.0F;
  for (std::size_t channel = 0; channel < left.rgb.size(); ++channel) {
    most =
        std::max(most, std::fabs(left.rgb.at(channel) - right.rgb.at(channel)));
  }
  return most;
}

// `rgb`, linear Rec.709, in ACEScg.
base::colorimetry::Color FromRec709(const std::array<float, 3>& rgb) {
  const auto& [red, green, blue] = rgb;
  return {.rgb = {
              (0.6131F * red) + (0.3395F * green) + (0.0474F * blue),
              (0.0702F * red) + (0.9164F * green) + (0.0135F * blue),
              (0.0206F * red) + (0.1096F * green) + (0.8698F * blue),
          }};
}

// Every color of Rec.709 comes back, on a grid of 17 steps per channel.
TEST(UpliftTest, GivesBackTheColorsOfRec709) {
  constexpr int kSteps = 16;
  for (int red = 0; red <= kSteps; ++red) {
    for (int green = 0; green <= kSteps; ++green) {
      for (int blue = 0; blue <= kSteps; ++blue) {
        const base::colorimetry::Color color =
            FromRec709({static_cast<float>(red) / kSteps,
                        static_cast<float>(green) / kSteps,
                        static_cast<float>(blue) / kSteps});
        EXPECT_LT(
            Difference(RoundTrip(color, SpectralKind::kReflectance), color),
            kUpliftError)
            << red << ", " << green << ", " << blue;
      }
    }
  }
}

// So does the color of every smooth reflectance that ACEScg holds, across its
// gamut. These are the polynomials with coefficients up to kSmooth. A
// reflectance is clamped to [0, 1]. So the test passes over the colors with a
// channel outside [0, 1].
TEST(UpliftTest, GivesBackTheColorsOfSmoothReflectances) {
  integrator::testing::SeededUniforms uniforms;
  const auto coefficient = [&uniforms] {
    return kSmooth * ((2.0F * uniforms.Next()) - 1.0F);
  };
  int held = 0;
  for (int sample = 0; sample < 4096; ++sample) {
    const SigmoidPolynomial reflectance(
        {coefficient(), coefficient(), coefficient()});
    const base::colorimetry::Color color =
        ColorOf([&](const PathWavelengths& wavelengths) {
          SampledSpectrum spectrum({reflectance(wavelengths.lanes.at(0)),
                                    reflectance(wavelengths.lanes.at(1)),
                                    reflectance(wavelengths.lanes.at(2)),
                                    reflectance(wavelengths.lanes.at(3))});
          return spectrum * WhiteAt(wavelengths, Tables());
        });
    if (!std::ranges::all_of(color.rgb, [](float channel) {
          return base::math::IsWithinUnit(channel);
        })) {
      continue;
    }
    ++held;
    EXPECT_LT(Difference(RoundTrip(color, SpectralKind::kReflectance), color),
              kUpliftError)
        << color.rgb.at(0) << ", " << color.rgb.at(1) << ", "
        << color.rgb.at(2);
  }
  EXPECT_GT(held, 2048);
}

// A gray is the same at every wavelength. It comes back to float's rounding.
// Black and white come back exactly.
TEST(UpliftTest, KeepsGraysExact) {
  const PathWavelengths wavelengths = SampleWavelengths(0.3F);
  for (const float value : {0.0F, 1e-4F, 0.18F, 0.5F, 0.73F, 0.999F, 1.0F}) {
    const SampledSpectrum gray =
        Uplift({.rgb = {value, value, value}}, SpectralKind::kReflectance,
               wavelengths, Tables());
    for (const float lane : gray.Lanes()) {
      EXPECT_NEAR(lane, value, 2e-7F);
    }
  }
  EXPECT_EQ(Uplift({.rgb = {1.0F, 1.0F, 1.0F}}, SpectralKind::kReflectance,
                   wavelengths, Tables()),
            SampledSpectrum(1.0F));
  EXPECT_EQ(Uplift({.rgb = {0.0F, 0.0F, 0.0F}}, SpectralKind::kReflectance,
                   wavelengths, Tables()),
            SampledSpectrum());
}

// Whatever is authored becomes a reflectance. That holds for AP1's own
// primaries, colors beyond white, negative colors and NaNs.
TEST(UpliftTest, NeverReflectsMoreThanItGets) {
  constexpr float kInfinity = std::numeric_limits<float>::infinity();
  constexpr float kNan = std::numeric_limits<float>::quiet_NaN();
  constexpr std::array kChannels = {-kInfinity, -0.5F,     0.0F,  1e-30F,
                                    0.02F,      0.5F,      0.98F, 1.0F,
                                    7.0F,       kInfinity, kNan};
  for (const float red : kChannels) {
    for (const float green : kChannels) {
      for (const float blue : kChannels) {
        const SigmoidPolynomial reflectance =
            ReflectanceOf({.rgb = {red, green, blue}}, Tables());
        for (std::size_t step = 0; step < kObserverSamples; ++step) {
          const float reflected = reflectance(
              kShortestWavelength + (static_cast<float>(step) * kObserverStep));
          EXPECT_GE(reflected, 0.0F) << red << ", " << green << ", " << blue;
          EXPECT_LE(reflected, 1.0F) << red << ", " << green << ", " << blue;
        }
      }
    }
  }
}

// An unbounded quantity and a light keep their size, above 1 as below. A light
// needs no white to be seen by. The error grows with the size, which is twice
// the largest channel.
TEST(UpliftTest, ScalesUnboundedColorsAndLights) {
  for (const SpectralKind kind :
       {SpectralKind::kUnbounded, SpectralKind::kIlluminant}) {
    for (const base::colorimetry::Color& color : {
             base::colorimetry::Color{.rgb = {1.0F, 0.85F, 0.6F}},
             base::colorimetry::Color{.rgb = {40.0F, 90.0F, 120.0F}},
             base::colorimetry::Color{.rgb = {1e-3F, 2e-4F, 3e-4F}},
         }) {
      const float largest = std::ranges::max(color.rgb);
      EXPECT_LT(Difference(RoundTrip(color, kind), color),
                2.0F * largest * kUpliftError)
          << largest;
    }
    EXPECT_EQ(Uplift({.rgb = {0.0F, 0.0F, 0.0F}}, kind, SampleWavelengths(0.0F),
                     Tables()),
              SampledSpectrum());
  }
}

}  // namespace
}  // namespace umbra::render::backend::spectrum
