// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The signal of an HDR10 movie, computed from pictures in PQ-encoded
// BT.2020 R′G′B′ (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md).
// The movie's OpenColorIO view outputs these pictures. This file computes
// three things:
// - the decode of the PQ curve;
// - the 10-bit Y′CbCr 4:2:0 samples that code a picture;
// - the content light levels measured over the movie.
// include/umbra/base/bridge/ffmpeg/movie.h explains PQ, Y′CbCr, 4:2:0, the
// limited range, MaxCLL and MaxFALL. This file is how umbra computes them.
//
// A picture arrives already encoded with PQ. OpenColorIO's view maps the
// scene's light to a display's light, tone-mapped to at most 1000 cd/m².
// The view then encodes it with PQ, as the display "Rec.2100-PQ - Display"
// expects. So the Y′CbCr conversion works on nonlinear R′G′B′. BT.2100
// defines its non-constant-luminance Y′CbCr that way. The light levels
// first decode PQ back into cd/m². They are the light the display emits for
// the movie, after the tone scale. A player compares them with the light
// its own display reaches.
//
// Why a movie's chroma is subsampled. The eye resolves fine detail in
// brightness far better than in color. Y′ carries brightness, and Cb and Cr
// carry color. A movie stores Cb and Cr at half the width and half the
// height, one pair per 2 × 2 block of pixels. That cuts a picture's samples
// from 3 per pixel to 1.5, before the codec compresses anything. Few viewers
// see the loss. An OpenEXR frame keeps every channel at full resolution. It
// is for compositing, where artists key and grade color edges. A movie is
// for watching.
//
// A block's pair is the mean of its four pixels' color differences, a box
// filter. The box filter places the chroma sample at the block's center.
// Cb and Cr are linear in R′G′B′. So averaging Cb and Cr gives the same
// result as averaging R′G′B′ first.
//
// The light levels. A pixel's light level is the greatest of its linear R,
// G and B. PQ is monotonic, so that level is the PQ decode of the pixel's
// greatest signal. MaxCLL is the greatest light level of any pixel of the
// movie. MaxFALL is the greatest mean light level of any one picture. Both
// are whole cd/m², rounded to the nearest.
//
// Sources:
// - ITU-R BT.2100-2, "Image parameter values for high dynamic range
//   television for use in production and international programme
//   exchange", 2018. It gives the Y′CbCr equations (table 6) and the 10-bit
//   limited range (table 9):
//
//     Y′ code      D = round((219·E′ + 16)·4)
//     Cb, Cr code  D = round((224·E′ + 128)·4)
//
// - SMPTE ST 2084:2014, "High Dynamic Range Electro-Optical Transfer
//   Function of Mastering Reference Displays",
//   DOI 10.5594/SMPTE.ST2084.2014. Its EOTF decodes a signal into luminance
//   (section 5).
// - CTA-861.3-A, "HDR Static Metadata Extensions", Consumer Technology
//   Association, 2016. It gives the computation of MaxCLL and MaxFALL
//   (annex P).

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/base/bridge/ffmpeg/movie.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::movie {

// The luminance of the PQ signal `signal`, from 0 to 10000 cd/m². The
// signal lies in [0, 1], and PqDecode clamps a signal outside that range.
[[nodiscard]] base::quantity::Nits<float> PqDecode(float signal);

// A picture's three planes of 10-bit limited-range samples, as
// base::bridge::ffmpeg::Picture views them. Y′ is at full size. Cb and Cr are
// at half the width and half the height. Rows run from the top. The caller
// keeps one YCbCrPicture from one picture to the next. Converting a movie then
// allocates the planes once.
struct YCbCrPicture {
  // Y′: width × height samples, from 64 (black) to 940 (white).
  std::vector<std::uint16_t> y;
  // Cb: (width / 2) × (height / 2) samples, from 64 to 960, centered on
  // 512.
  std::vector<std::uint16_t> cb;
  // Cr: the same shape and range as Cb.
  std::vector<std::uint16_t> cr;

  // The planes, as the movie encodes them.
  [[nodiscard]] base::bridge::ffmpeg::Picture View() const UMBRA_LIFETIMEBOUND {
    return {.y = y, .cb = cb, .cr = cr};
  }
};

// Converts `signal` into `planes`, which ToYCbCr420 resizes to fit.
// `signal` is a picture in PQ-encoded BT.2020 R′G′B′:
// - `size` is its width, then its height, both even and positive;
// - it holds width × height pixels, one after another, rows from the top.
// The output is BT.2020's non-constant-luminance Y′CbCr, in 10-bit limited
// range. The color differences are averaged over each 2 × 2 block.
// ToYCbCr420 first clamps each component to [0, 1], and takes a NaN as 0.
void ToYCbCr420(std::span<const std::array<float, 3>> signal,
                std::array<std::int32_t, 2> size, YCbCrPicture& planes);

// The content light levels of a movie, measured picture by picture.
class LightLevels {
 public:
  // Measures `signal`, a picture in PQ-encoded R′G′B′, one value per pixel.
  // Add clamps components to [0, 1] and takes a NaN as 0, as ToYCbCr420
  // does.
  void Add(std::span<const std::array<float, 3>> signal);

  // MaxCLL and MaxFALL of the pictures added, in whole cd/m². Both are 0
  // before the first picture.
  [[nodiscard]] base::bridge::ffmpeg::ContentLightLevel Measured() const;

 private:
  // The greatest light level of a pixel so far.
  base::quantity::Nits<double> max_content_;
  // The greatest mean light level of a picture so far.
  base::quantity::Nits<double> max_frame_average_;
};

}  // namespace umbra::movie

UMBRA_ASSUME_NONNULL_END
