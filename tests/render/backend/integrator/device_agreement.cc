// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the films of two devices are compared, as device_agreement.h says:
// FilmsAgree goes pixel by pixel. LightAgrees goes pixel by pixel too, and then
// compares the mean of each channel.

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

// Whether `actual` agrees with `expected` within `tolerance`, relative to
// the larger of the two.
bool LightValuesAgree(float expected, float actual, float tolerance) {
  return std::fabs(expected - actual) <=
         tolerance * std::fmax(std::fabs(expected), std::fabs(actual));
}

// The pixels of `cpu` and `gpu` that differ by more than `tolerance` in a
// channel, relative to their larger value.
std::size_t DivergedPixels(std::span<const float> cpu,
                           std::span<const float> gpu, std::size_t channels,
                           float tolerance) {
  std::size_t diverged = 0;
  for (std::size_t pixel = 0; pixel < cpu.size() / channels; ++pixel) {
    for (std::size_t channel = 0; channel < channels; ++channel) {
      const std::size_t at = (pixel * channels) + channel;
      if (!LightValuesAgree(cpu.subspan(at, 1).front(),
                            gpu.subspan(at, 1).front(), tolerance)) {
        ++diverged;
        break;
      }
    }
  }
  return diverged;
}

// The mean of channel `channel` of `film`, of `channels` channels.
double MeanOf(std::span<const float> film, std::size_t channels,
              std::size_t channel) {
  double sum = 0.0;
  for (std::size_t at = channel; at < film.size(); at += channels) {
    sum += static_cast<double>(film.subspan(at, 1).front());
  }
  return sum / static_cast<double>(film.size() / channels);
}

}  // namespace

::testing::AssertionResult LightAgrees(std::span<const float> cpu,
                                       std::span<const float> gpu,
                                       std::size_t channels,
                                       const LightAgreement& agreement) {
  if (channels == 0 || cpu.size() != gpu.size() || cpu.size() % channels != 0) {
    return ::testing::AssertionFailure()
           << "films of " << cpu.size() << " and " << gpu.size()
           << " values are not alike films of " << channels << " channels";
  }
  const std::size_t diverged =
      DivergedPixels(cpu, gpu, channels, agreement.tolerance);
  if (diverged > agreement.most_diverged) {
    return ::testing::AssertionFailure()
           << diverged << " pixels differ by more than " << agreement.tolerance
           << " of their value, more than the " << agreement.most_diverged
           << " allowed";
  }
  for (std::size_t channel = 0; channel < channels; ++channel) {
    const double expected = MeanOf(cpu, channels, channel);
    const double actual = MeanOf(gpu, channels, channel);
    if (std::fabs(expected - actual) >
        static_cast<double>(agreement.mean_tolerance) *
            std::fmax(std::fabs(expected), std::fabs(actual))) {
      return ::testing::AssertionFailure()
             << "channel " << channel << " has a mean of " << expected
             << " on the CPU and " << actual << " on the GPU";
    }
  }
  return ::testing::AssertionSuccess()
         << diverged << " pixels differ, of at most "
         << agreement.most_diverged;
}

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
