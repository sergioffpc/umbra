// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a picture becomes the numbers that a movie stores, and how its light is
// measured. include/umbra/movie/hdr10.h explains both.
//
// ToYCbCr420 goes over the picture one block of 2 × 2 pixels at a time:
// 1. For each of the four pixels:
//    a. Bring R′, G′ and B′ into [0, 1]. A NaN becomes 0.
//    b. Compute Y′, and store its code.
//    c. Compute Cb and Cr.
// 2. Average the four Cb, and the four Cr. Store the codes of the two means.
//
// LightLevels::Add goes over the picture one pixel at a time:
// 1. Bring R′, G′ and B′ into [0, 1], as above.
// 2. Decode the greatest of the three into light. That is the light level of
//    the pixel.
// 3. Keep the greatest light level so far, and add the level to a sum.
// The sum over the number of pixels is the mean of the picture. Add keeps the
// greatest mean so far.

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

// The constants m₁, m₂, c₁, c₂ and c₃ of the curve PQ, from SMPTE ST 2084.
// include/umbra/base/bridge/ffmpeg/movie.h gives the curve.
constexpr double kM1 = 2610.0 / 16384.0;
constexpr double kM2 = 2523.0 / 4096.0 * 128.0;
constexpr double kC1 = 3424.0 / 4096.0;
constexpr double kC2 = 2413.0 / 4096.0 * 32.0;
constexpr double kC3 = 2392.0 / 4096.0 * 32.0;
// The most light that PQ can say, which the signal 1 stands for.
constexpr base::quantity::Nits<double> kPqPeak(10000.0);

// How much R′ and B′ count in Y′, from BT.2020: its K_R and K_B. The three
// weights add up to 1, so a white pixel has Y′ = 1.
constexpr float kKr = 0.2627F;
constexpr float kKb = 0.0593F;
// How much G′ counts in Y′: the rest.
constexpr float kKg = 1.0F - kKr - kKb;

// How a number becomes a 10-bit code: the number times the scale, plus the
// offset (BT.2100, table 9). Y′ goes from 0 to 1, so its codes go from 64 to
// 64 + 876 = 940. Cb and Cr go from −0.5 to 0.5, so theirs go from
// 512 − 448 = 64 to 512 + 448 = 960.
constexpr float kLumaScale = 876.0F;
constexpr float kLumaOffset = 64.0F;
constexpr float kChromaScale = 896.0F;
constexpr float kChromaOffset = 512.0F;

// `value` clamped to [0, 1], or 0 when `value` is a NaN.
float Unit(float value) {
  return std::isnan(value) ? 0.0F : base::math::Clamp(value, 0.0F, 1.0F);
}

// The pixel `signal` with each of its three numbers brought into [0, 1].
std::array<float, 3> UnitSignal(const std::array<float, 3>& signal) {
  return {Unit(signal.at(0)), Unit(signal.at(1)), Unit(signal.at(2))};
}

// The Cb and the Cr of a pixel, or their sum over several. They are not a point
// of space, so they are not one of umbra's math types.
struct ColorDifferences {
  // How much bluer the pixel is than its brightness, from B′ − Y′.
  float cb = 0.0F;
  // How much redder it is, from R′ − Y′.
  float cr = 0.0F;
};

// The sum of two pixels' Cb, and the sum of their Cr.
ColorDifferences operator+(const ColorDifferences& left,
                           const ColorDifferences& right) {
  return {.cb = left.cb + right.cb, .cr = left.cr + right.cr};
}

// The whole number nearest to `code`, which lies between 0 and 1023.
std::uint16_t Code(float code) {
  return static_cast<std::uint16_t>(std::lround(code));
}

// The Cb and the Cr of a pixel. `rgb` holds its R′, G′ and B′, and `luma` is
// its Y′. Pure blue has the greatest B′ − Y′, 1 − K_B. The division by twice
// that makes its Cb 0.5. Red and Cr are alike.
ColorDifferences DifferencesOf(const std::array<float, 3>& rgb, float luma) {
  return {
      .cb = (rgb.at(2) - luma) / (2.0F * (1.0F - kKb)),
      .cr = (rgb.at(0) - luma) / (2.0F * (1.0F - kKr)),
  };
}

// Stores the code of the Y′ of pixel `index` of `signal` in `luma`, at the same
// index. Returns the pixel's Cb and Cr.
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
  // PQ, solved for the light. With E′ the signal, p is E′ to the power 1/m₂:
  //
  //   luminance = 10000 · (max(p − c₁, 0) / (c₂ − c₃·p))^(1/m₁)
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
    // A greater signal stands for more light, so the greatest of the three
    // gives the pixel's light level.
    const base::quantity::Nits<double> level(
        PqDecode(std::max({rgb.at(0), rgb.at(1), rgb.at(2)})));
    max_content_ = std::max(max_content_, level);
    sum += level;
  }
  max_frame_average_ =
      std::max(max_frame_average_, sum / static_cast<double>(signal.size()));
}

base::bridge::ffmpeg::ContentLightLevel LightLevels::Measured() const {
  // `level` rounded to whole cd/m². It is at most 10000, so it fits 16 bits.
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
