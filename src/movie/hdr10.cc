// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The PQ curve, the Y′CbCr 4:2:0 conversion and the light levels of
// include/umbra/movie/hdr10.h, which explains them.
//
// How a picture becomes Y′CbCr 4:2:0:
//   1. Clamp each pixel's R′G′B′ to [0, 1], a NaN to 0.
//   2. Y′ of each pixel, the dot product of R′G′B′ with BT.2020's weights,
//      quantized to its limited range.
//   3. For each 2 × 2 block, the mean of its four pixels' Cb and Cr,
//      quantized to theirs.

#include "umbra/movie/hdr10.h"

#include <Imath/ImathFun.h>
#include <Imath/ImathVec.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/ext/ffmpeg/movie.h"

namespace umbra::movie {
namespace {

// SMPTE ST 2084's constants; see include/umbra/ext/ffmpeg/movie.h.
constexpr double kM1 = 2610.0 / 16384.0;
constexpr double kM2 = 2523.0 / 4096.0 * 128.0;
constexpr double kC1 = 3424.0 / 4096.0;
constexpr double kC2 = 2413.0 / 4096.0 * 32.0;
constexpr double kC3 = 2392.0 / 4096.0 * 32.0;
// PQ's peak, in cd/m²: the luminance of the signal 1.
constexpr double kPqPeak = 10000.0;

// BT.2020's non-constant-luminance weights of R′ and B′; G′'s is the rest.
constexpr float kKr = 0.2627F;
constexpr float kKb = 0.0593F;
// The weights of R′, G′ and B′ in Y′.
const Imath::V3f kLumaWeights(kKr, 1.0F - kKr - kKb, kKb);

// The 10-bit limited range of BT.2100's table 9: Y′ spans 876 codes from 64,
// Cb and Cr 896 codes around 512.
constexpr float kLumaScale = 876.0F;
constexpr float kLumaOffset = 64.0F;
constexpr float kChromaScale = 896.0F;
constexpr float kChromaOffset = 512.0F;

// `value` clamped to [0, 1], 0 when it is not a number.
float Unit(float value) {
  return std::isnan(value) ? 0.0F : Imath::clamp(value, 0.0F, 1.0F);
}

// `signal` with each component through Unit.
Imath::V3f UnitSignal(const Imath::V3f& signal) {
  return {Unit(signal.x), Unit(signal.y), Unit(signal.z)};
}

// The nearest code to `code`, already within the range of 10 bits.
std::uint16_t Code(float code) {
  return static_cast<std::uint16_t>(std::lround(code));
}

// The color differences Cb and Cr of a pixel of R′G′B′ `rgb` and luma
// `luma`.
Imath::V2f ColorDifferences(const Imath::V3f& rgb, float luma) {
  return {(rgb.z - luma) / (2.0F * (1.0F - kKb)),
          (rgb.x - luma) / (2.0F * (1.0F - kKr))};
}

// Codes pixel `index` of `signal` into its Y′ sample in `luma`, and gives
// its color differences.
Imath::V2f CodePixel(std::span<const Imath::V3f> signal, std::size_t index,
                     std::vector<std::uint16_t>& luma) {
  const Imath::V3f rgb = UnitSignal(signal.subspan(index, 1).front());
  const float value = rgb.dot(kLumaWeights);
  luma.at(index) = Code((kLumaScale * value) + kLumaOffset);
  return ColorDifferences(rgb, value);
}

}  // namespace

float PqEncode(float luminance) {
  const double normalized =
      Imath::clamp(static_cast<double>(luminance), 0.0, kPqPeak) / kPqPeak;
  const double power = std::pow(normalized, kM1);
  return static_cast<float>(
      std::pow((kC1 + (kC2 * power)) / (1.0 + (kC3 * power)), kM2));
}

float PqDecode(float signal) {
  const double power =
      std::pow(Imath::clamp(static_cast<double>(signal), 0.0, 1.0), 1.0 / kM2);
  const double numerator = std::max(power - kC1, 0.0);
  return static_cast<float>(
      kPqPeak * std::pow(numerator / (kC2 - (kC3 * power)), 1.0 / kM1));
}

void ToYCbCr420(std::span<const Imath::V3f> signal,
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
      const Imath::V2f differences = (CodePixel(signal, top, planes.y) +
                                      CodePixel(signal, top + 1, planes.y) +
                                      CodePixel(signal, bottom, planes.y) +
                                      CodePixel(signal, bottom + 1, planes.y)) /
                                     4.0F;
      const std::size_t block = ((row / 2) * (width / 2)) + (column / 2);
      planes.cb.at(block) =
          Code((kChromaScale * differences.x) + kChromaOffset);
      planes.cr.at(block) =
          Code((kChromaScale * differences.y) + kChromaOffset);
    }
  }
}

void LightLevels::Add(std::span<const Imath::V3f> signal) {
  if (signal.empty()) {
    return;
  }
  double sum = 0.0;
  for (const Imath::V3f& pixel : signal) {
    const Imath::V3f rgb = UnitSignal(pixel);
    // PQ is monotonic: the brightest component decodes to the brightest
    // light.
    const auto level =
        static_cast<double>(PqDecode(std::max({rgb.x, rgb.y, rgb.z})));
    max_content_ = std::max(max_content_, level);
    sum += level;
  }
  max_frame_average_ =
      std::max(max_frame_average_, sum / static_cast<double>(signal.size()));
}

ext::ffmpeg::ContentLightLevel LightLevels::Measured() const {
  // Within PQ's peak, whole cd/m² fit 16 bits.
  return {
      .max_content_light_level =
          static_cast<std::uint16_t>(std::lround(max_content_)),
      .max_frame_average_light_level =
          static_cast<std::uint16_t>(std::lround(max_frame_average_)),
  };
}

}  // namespace umbra::movie
