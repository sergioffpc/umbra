// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The PQ decode, the Y′CbCr 4:2:0 conversion and the light levels.
// include/umbra/movie/hdr10.h explains them.
//
// How a picture becomes Y′CbCr 4:2:0:
// 1. Clamp each pixel's R′G′B′ to [0, 1], and take a NaN as 0.
// 2. Compute each pixel's Y′, the dot product of R′G′B′ with BT.2020's
//    weights. Quantize it to Y′'s limited range.
// 3. Average the Cb and Cr of the four pixels of each 2 × 2 block. Quantize
//    the means to the limited range of Cb and Cr.

#include "umbra/movie/hdr10.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/base/bridge/ffmpeg/movie.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::movie {
namespace {

// SMPTE ST 2084's constants; see include/umbra/base/bridge/ffmpeg/movie.h.
constexpr double kM1 = 2610.0 / 16384.0;
constexpr double kM2 = 2523.0 / 4096.0 * 128.0;
constexpr double kC1 = 3424.0 / 4096.0;
constexpr double kC2 = 2413.0 / 4096.0 * 32.0;
constexpr double kC3 = 2392.0 / 4096.0 * 32.0;
// PQ's peak: the luminance of the signal 1.
constexpr base::quantity::Nits<double> kPqPeak(10000.0);

// BT.2020's non-constant-luminance weights of R′ and B′. The weight of G′
// is the rest.
constexpr float kKr = 0.2627F;
constexpr float kKb = 0.0593F;
// The weight of G′ in Y′.
constexpr float kKg = 1.0F - kKr - kKb;

// The 10-bit limited range of BT.2100's table 9. Y′ spans 876 codes from
// 64. Cb and Cr span 896 codes, centered on 512.
constexpr float kLumaScale = 876.0F;
constexpr float kLumaOffset = 64.0F;
constexpr float kChromaScale = 896.0F;
constexpr float kChromaOffset = 512.0F;

// `value` clamped to [0, 1], or 0 when `value` is a NaN.
float Unit(float value) {
  return std::isnan(value) ? 0.0F : base::math::Clamp(value, 0.0F, 1.0F);
}

// `signal` with each component through Unit.
std::array<float, 3> UnitSignal(const std::array<float, 3>& signal) {
  return {Unit(signal.at(0)), Unit(signal.at(1)), Unit(signal.at(2))};
}

// The color differences of a pixel, or their mean over a block. They are
// not a point of space, so they are not one of umbra's math types.
struct ColorDifferences {
  // Cb, from the blue difference B′ − Y′.
  float cb = 0.0F;
  // Cr, from the red difference R′ − Y′.
  float cr = 0.0F;
};

// The sum of two pixels' color differences.
ColorDifferences operator+(const ColorDifferences& left,
                           const ColorDifferences& right) {
  return {.cb = left.cb + right.cb, .cr = left.cr + right.cr};
}

// The nearest whole code to `code`. `code` already lies within the range of
// 10 bits.
std::uint16_t Code(float code) {
  return static_cast<std::uint16_t>(std::lround(code));
}

// The color differences Cb and Cr of a pixel of R′G′B′ `rgb` and luma
// `luma`.
ColorDifferences DifferencesOf(const std::array<float, 3>& rgb, float luma) {
  return {
      .cb = (rgb.at(2) - luma) / (2.0F * (1.0F - kKb)),
      .cr = (rgb.at(0) - luma) / (2.0F * (1.0F - kKr)),
  };
}

// Codes pixel `index` of `signal` into its Y′ sample in `luma`. Returns the
// pixel's color differences.
ColorDifferences CodePixel(std::span<const std::array<float, 3>> signal,
                           std::size_t index,
                           std::vector<std::uint16_t>& luma) {
  const std::array<float, 3> rgb = UnitSignal(signal.subspan(index, 1).front());
  // Y′ = Kr R′ + Kg G′ + Kb B′.
  const float value = (rgb.at(0) * kKr) + (rgb.at(1) * kKg) + (rgb.at(2) * kKb);
  luma.at(index) = Code((kLumaScale * value) + kLumaOffset);
  return DifferencesOf(rgb, value);
}

}  // namespace

base::quantity::Nits<float> PqDecode(float signal) {
  const double power = std::pow(
      base::math::Clamp(static_cast<double>(signal), 0.0, 1.0), 1.0 / kM2);
  const double numerator = std::max(power - kC1, 0.0);
  return base::quantity::Nits<float>(
      kPqPeak * std::pow(numerator / (kC2 - (kC3 * power)), 1.0 / kM1));
}

void ToYCbCr420(std::span<const std::array<float, 3>> signal,
                std::array<std::int32_t, 2> size, YCbCrPicture& planes) {
  const auto width = static_cast<std::size_t>(size.at(0));
  const auto height = static_cast<std::size_t>(size.at(1));
  planes.y.resize(width * height);
  planes.cb.resize((width / 2) * (height / 2));
  planes.cr.resize((width / 2) * (height / 2));
  for (std::size_t row = 0; row < height; row += 2) {
    for (std::size_t column = 0; column < width; column += 2) {
      // The block's top left pixel, and the one below it.
      const std::size_t top = (row * width) + column;
      const std::size_t bottom = top + width;
      const ColorDifferences sum = CodePixel(signal, top, planes.y) +
                                   CodePixel(signal, top + 1, planes.y) +
                                   CodePixel(signal, bottom, planes.y) +
                                   CodePixel(signal, bottom + 1, planes.y);
      const std::size_t block = ((row / 2) * (width / 2)) + (column / 2);
      // The block's mean.
      planes.cb.at(block) =
          Code((kChromaScale * (sum.cb / 4.0F)) + kChromaOffset);
      planes.cr.at(block) =
          Code((kChromaScale * (sum.cr / 4.0F)) + kChromaOffset);
    }
  }
}

void LightLevels::Add(std::span<const std::array<float, 3>> signal) {
  if (signal.empty()) {
    return;
  }
  base::quantity::Nits<double> sum;
  for (const std::array<float, 3>& pixel : signal) {
    const std::array<float, 3> rgb = UnitSignal(pixel);
    // PQ is monotonic, so the brightest component decodes to the brightest
    // light.
    const base::quantity::Nits<double> level(
        PqDecode(std::max({rgb.at(0), rgb.at(1), rgb.at(2)})));
    max_content_ = std::max(max_content_, level);
    sum += level;
  }
  max_frame_average_ =
      std::max(max_frame_average_, sum / static_cast<double>(signal.size()));
}

base::bridge::ffmpeg::ContentLightLevel LightLevels::Measured() const {
  // `level` rounded to whole cd/m². Within PQ's peak, they fit 16 bits.
  const auto whole = [](base::quantity::Nits<double> level) {
    constexpr base::quantity::Nits<double> kNit(1.0);
    return base::quantity::Nits<std::uint16_t>(
        static_cast<std::uint16_t>(std::lround(level / kNit)));
  };
  return {
      .max_content_light_level = whole(max_content_),
      .max_frame_average_light_level = whole(max_frame_average_),
  };
}

}  // namespace umbra::movie
