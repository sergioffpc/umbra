// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a path's sampled spectrum (see
// include/umbra/render/backend/spectrum/sampled_spectrum.h).
//
// Light of one wavelength stays at that wavelength when it meets a surface. So
// the arithmetic has to work on each of the four wavelengths apart, and no
// wavelength may reach into another. Neither a color nor a plain number may
// pass for a spectrum by accident.

#include "umbra/render/backend/spectrum/sampled_spectrum.h"

#include <gtest/gtest.h>

#include <type_traits>

#include "umbra/base/colorimetry/color.h"

namespace umbra::render::backend::spectrum {
namespace {

// A number becomes a spectrum only where the code says so. A color never does,
// since its channels are not wavelengths.
static_assert(!std::is_convertible_v<float, SampledSpectrum>);
static_assert(
    !std::is_constructible_v<SampledSpectrum, base::colorimetry::Color>);

// A spectrum that nothing was added to holds no light: 0 at every wavelength.
TEST(SampledSpectrumTest, IsBlackByDefault) {
  EXPECT_EQ(SampledSpectrum(), SampledSpectrum(0.0F));
}

// Each of the four results comes from the two numbers in the same place alone,
// for a product, for a sum and for a scale.
TEST(SampledSpectrumTest, ComputesEachWavelengthApart) {
  const SampledSpectrum light({1.0F, 2.0F, 3.0F, 4.0F});
  const SampledSpectrum throughput({0.5F, 0.25F, 0.0F, 1.0F});
  EXPECT_EQ(light * throughput, SampledSpectrum({0.5F, 0.5F, 0.0F, 4.0F}));
  EXPECT_EQ(light + throughput, SampledSpectrum({1.5F, 2.25F, 3.0F, 5.0F}));
  EXPECT_EQ(2.0F * light, SampledSpectrum({2.0F, 4.0F, 6.0F, 8.0F}));
}

}  // namespace
}  // namespace umbra::render::backend::spectrum
