// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The comparison of two device films of device_agreement.h, pixel by pixel.

#include "device_agreement.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <optional>
#include <span>

namespace umbra::render::backend::integrator::testing {
namespace {

// Whether `actual` agrees with `expected` within `tolerance`, relative to
// the larger of 1 and |expected|. When either value is infinite, the two
// must be equal.
bool ValuesAgree(float expected, float actual, float tolerance) {
  if (std::isinf(expected) || std::isinf(actual)) {
    return expected == actual;
  }
  const float scale = std::fmax(1.0F, std::fabs(expected));
  return std::fabs(expected - actual) <= tolerance * scale;
}

// Whether the pixel at `pixel` of `cpu` and `gpu` agrees in every channel.
bool PixelAgrees(std::span<const float> cpu, std::span<const float> gpu,
                 std::size_t pixel, std::size_t channels, float tolerance) {
  const std::span<const float> expected =
      cpu.subspan(pixel * channels, channels);
  const std::span<const float> actual = gpu.subspan(pixel * channels, channels);
  for (std::size_t channel = 0; channel < channels; ++channel) {
    if (!ValuesAgree(expected.subspan(channel, 1).front(),
                     actual.subspan(channel, 1).front(), tolerance)) {
      return false;
    }
  }
  return true;
}

}  // namespace

::testing::AssertionResult FilmsAgree(std::span<const float> cpu,
                                      std::span<const float> gpu,
                                      std::size_t channels,
                                      const Agreement& agreement) {
  if (channels == 0 || cpu.size() != gpu.size() || cpu.size() % channels != 0) {
    return ::testing::AssertionFailure()
           << "films of " << cpu.size() << " and " << gpu.size()
           << " values are not alike films of " << channels << " channels";
  }
  std::size_t mismatches = 0;
  std::optional<std::size_t> first;
  for (std::size_t pixel = 0; pixel < cpu.size() / channels; ++pixel) {
    if (!PixelAgrees(cpu, gpu, pixel, channels, agreement.tolerance)) {
      ++mismatches;
      first = first.value_or(pixel);
    }
  }
  if (mismatches > agreement.most_mismatches) {
    const std::size_t at = first.value_or(0) * channels;
    return ::testing::AssertionFailure()
           << mismatches << " pixels differ by more than "
           << agreement.tolerance << ", more than the "
           << agreement.most_mismatches << " allowed; the first, pixel "
           << first.value_or(0) << ", has " << cpu.subspan(at, 1).front()
           << " on the CPU and " << gpu.subspan(at, 1).front()
           << " on the GPU in its first channel";
  }
  return ::testing::AssertionSuccess()
         << mismatches << " pixels differ, of at most "
         << agreement.most_mismatches;
}

}  // namespace umbra::render::backend::integrator::testing
