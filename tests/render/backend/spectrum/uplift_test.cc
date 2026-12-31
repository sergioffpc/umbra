// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the uplift (see include/umbra/render/backend/spectrum/uplift.h). The
// tests check two properties:
//
// - The spectrum of a color, seen under white, gives the color back. It is
//   within kUpliftError wherever a surface can have the color.
// - A reflectance lies from 0 to 1, whatever color it is asked for. A surface
//   sends back no more light than it gets.
//
// Not every color is one that a surface can have. So the tests go the other way
// about. They first make a smooth reflectance, and then take its color, which a
// surface has for certain. They also try the colors of Rec.709 as they are,
// since scenes are mostly authored in Rec.709.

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
#include "umbra/base/quantity/uniform_number.h"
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

// The color of `light`, the average of what the paths see of it. `light` is
// callable as SampledSpectrum(const PathWavelengths&). The heroes of the paths
// lie at the middles of equal parts of the visible range, so the wavelengths of
// all the paths together lie 0.9 nm apart.
template <typename Light>
base::colorimetry::Color ColorOf(const Light& light) {
  constexpr int kPaths = 128;
  std::array<float, 3> mean{};
  for (int path = 0; path < kPaths; ++path) {
    const PathWavelengths wavelengths =
        SampleWavelengths(base::quantity::UniformNumber(
            (static_cast<float>(path) + 0.5F) / kPaths));
    const base::colorimetry::Xyz seen =
        ToXyz(light(wavelengths), wavelengths, Tables());
    for (std::size_t channel = 0; channel < mean.size(); ++channel) {
      mean.at(channel) += seen.xyz.at(channel) / kPaths;
    }
  }
  return base::colorimetry::ToAcescg({.xyz = mean});
}

// The color that the uplift of `color` as a quantity of `kind` has. An
// illuminant is light, and is seen as it is. The other kinds are seen under
// white.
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

// So does the color of every smooth reflectance that ACEScg holds. The test
// draws the reflectances at random, with coefficients up to kSmooth. The uplift
// clamps a color to [0, 1]. So the test leaves out the colors with a channel
// outside it, and checks at the end that more than half are left.
TEST(UpliftTest, GivesBackTheColorsOfSmoothReflectances) {
  integrator::testing::SeededUniforms uniforms;
  const auto coefficient = [&uniforms] {
    return kSmooth * ((2.0F * uniforms.Next().Value()) - 1.0F);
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

// A gray sends back the same share at every wavelength. It comes back to
// float's rounding, and black and white come back exactly.
TEST(UpliftTest, KeepsGraysExact) {
  const PathWavelengths wavelengths =
      SampleWavelengths(base::quantity::UniformNumber(0.3F));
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

// Whatever is authored becomes a reflectance from 0 to 1. The test tries colors
// that no surface has, colors beyond white, negative colors, infinities and
// NaNs, at every wavelength of the table.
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

// An unbounded quantity and a light keep their size, far above 1 and far below
// it. The uplift works on a color whose largest channel is 1/2, and scales the
// result by twice the largest channel. The error grows by the same factor.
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
    EXPECT_EQ(Uplift({.rgb = {0.0F, 0.0F, 0.0F}}, kind,
                     SampleWavelengths(base::quantity::UniformNumber(0.0F)),
                     Tables()),
              SampledSpectrum());
  }
}

}  // namespace
}  // namespace umbra::render::backend::spectrum
