// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The signal of an HDR10 movie, computed from pictures in PQ-encoded
// BT.2020 R′G′B′, the output of the movie's OpenColorIO view
// (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md): the PQ curve
// itself, the 10-bit Y′CbCr 4:2:0 samples a picture is coded as, and the
// content light levels measured over the movie. What PQ, Y′CbCr, 4:2:0,
// the limited range, MaxCLL and MaxFALL are is explained in
// include/umbra/ext/ffmpeg/movie.h; this file is how umbra computes them.
//
// A picture arrives already through PQ: OpenColorIO's view maps the scene's
// light to a display's, tone-mapped to at most 1000 cd/m², and encodes it
// with PQ, as the display "Rec.2100-PQ - Display" expects. So the Y′CbCr
// conversion works on nonlinear R′G′B′, as BT.2100's non-constant-luminance
// Y′CbCr is defined, and the light levels decode PQ back into cd/m² first:
// they are the light the display emits for the movie, after the tone scale,
// which is what a player compares with the light its own display reaches.
//
// Why a movie's chroma is subsampled: the eye resolves fine detail in
// brightness, carried by Y′, far better than in color, carried by Cb and
// Cr. Storing Cb and Cr at half the width and half the height, one pair per
// 2 × 2 block of pixels, halves the samples of a picture, from 3 per pixel to
// 1.5, before the codec compresses anything, at a loss few viewers see. An
// OpenEXR frame keeps every channel at full resolution, since it is for
// compositing, where color edges are keyed and graded; a movie is for
// watching. The pair of a block is the mean of the color differences of its
// four pixels, a box filter, which places the chroma sample at the block's
// center. Averaging Cb and Cr is the same as averaging R′G′B′ first, since
// both are linear in R′G′B′.
//
// The light levels: a pixel's light level is the greatest of its linear R,
// G and B, since PQ is monotonic, the PQ decode of its greatest signal. MaxCLL
// is the greatest light level of any pixel of the movie, and MaxFALL the
// greatest over its pictures of a picture's mean light level. Both are
// whole cd/m², rounded to the nearest.
//
// Sources:
// - ITU-R BT.2100-2, "Image parameter values for high dynamic range
//   television for use in production and international programme
//   exchange", 2018; the Y′CbCr equations (table 6) and the 10-bit limited
//   range, D = round((219·E′ + 16)·4) for Y′ and round((224·E′ + 128)·4) for
//   Cb and Cr (table 9).
// - SMPTE ST 2084:2014, "High Dynamic Range Electro-Optical Transfer
//   Function of Mastering Reference Displays",
//   DOI 10.5594/SMPTE.ST2084.2014; the curve and its inverse (section 5).
// - CTA-861.3-A, "HDR Static Metadata Extensions", Consumer Technology
//   Association, 2016; the computation of MaxCLL and MaxFALL (annex P).

#ifndef UMBRA_MOVIE_HDR10_H_
#define UMBRA_MOVIE_HDR10_H_

#include <Imath/ImathVec.h>

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/ext/ffmpeg/movie.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::movie {

// The PQ signal, in [0, 1], of `luminance`, in cd/m² from 0 to 10000;
// luminances outside are clamped to that range.
[[nodiscard]] float PqEncode(float luminance);

// The luminance, in cd/m² from 0 to 10000, of the PQ signal `signal`, in
// [0, 1]; signals outside are clamped to that range.
[[nodiscard]] float PqDecode(float signal);

// A picture's three planes of 10-bit limited-range samples, as
// ext::ffmpeg::Picture views them: Y′ at full size, Cb and Cr at half the
// width and half the height, rows from the top. Kept from one picture to the
// next, so that converting a movie allocates its planes once.
struct YCbCrPicture {
  // Y′: width × height samples, from 64 (black) to 940.
  std::vector<std::uint16_t> y;
  // Cb: (width / 2) × (height / 2) samples, from 64 to 960 around 512.
  std::vector<std::uint16_t> cb;
  // Cr: as Cb.
  std::vector<std::uint16_t> cr;

  // The planes, as the movie encodes them.
  [[nodiscard]] ext::ffmpeg::Picture View() const UMBRA_LIFETIMEBOUND {
    return {.y = y, .cb = cb, .cr = cr};
  }
};

// Converts `signal`, a picture of `size` (width then height, both even and
// positive) in PQ-encoded BT.2020 R′G′B′, one pixel after another, rows from
// the top, into `planes`, resized to fit: BT.2020's non-constant-luminance
// Y′CbCr, the color differences averaged over each 2 × 2 block, in 10-bit
// limited range. Each component is clamped to [0, 1] first, and one that is
// not a number is taken as 0. `signal` holds width × height pixels.
void ToYCbCr420(std::span<const Imath::V3f> signal,
                std::array<std::int32_t, 2> size, YCbCrPicture& planes);

// The content light levels of a movie, measured picture by picture.
class LightLevels {
 public:
  // Measures `signal`, a picture in PQ-encoded R′G′B′, one value per
  // pixel; components outside [0, 1] are clamped, and one that is not a
  // number is taken as 0, as ToYCbCr420 codes them.
  void Add(std::span<const Imath::V3f> signal);

  // MaxCLL and MaxFALL of the pictures added, in whole cd/m²; both 0 before
  // any.
  [[nodiscard]] ext::ffmpeg::ContentLightLevel Measured() const;

 private:
  // The greatest light level of a pixel so far, in cd/m².
  double max_content_ = 0.0;
  // The greatest mean light level of a picture so far, in cd/m².
  double max_frame_average_ = 0.0;
};

}  // namespace umbra::movie

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_MOVIE_HDR10_H_
