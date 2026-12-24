// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The numbers that a movie stores for a picture, and how bright the movie gets.
// This file owns chroma subsampling, and how umbra measures MaxCLL and MaxFALL.
//
// Where it stands. Encode makes a movie from the frames of a render
// (include/umbra/movie/encode.h). It has converted each frame for the screen by
// the time this file gets it. The picture is then a red, a green and a blue
// number for each pixel, each from 0 to 1. They are R′, G′ and B′. The mark
// says that such a number is not an amount of light itself. It is a signal: a
// code for an amount of light, on the curve PQ. The signal 0.75 stands for
// about 1000 cd/m², the unit of how bright a surface looks, and 0.51 for about
// 100. The three belong to the red, green and blue of BT.2020, the standard for
// ultra-high-definition television. This file does three things with them:
// - PqDecode turns a signal back into light;
// - ToYCbCr420 turns a picture into the numbers that the movie stores;
// - LightLevels measures how bright the pictures are.
//
// include/umbra/base/bridge/ffmpeg/movie.h explains PQ, why a movie stores
// brightness and color apart, and what a player does with MaxCLL and MaxFALL.
//
// Brightness and color. A movie does not store R′, G′ and B′. It stores three
// other numbers that say the same:
// - Y′ is the brightness, a mean of the three in which they do not count the
//   same. Green counts 68 %, red 26 %, and blue 6 %.
// - Cb says how much bluer the pixel is than its brightness alone: it is B′
//   minus Y′, scaled to lie between −0.5 and 0.5.
// - Cr says the same of red, from R′ minus Y′.
//
// A gray pixel has the same R′, G′ and B′, so its Cb and Cr are 0. The movie
// stores each number as a code, a whole number of 10 bits. These are the codes
// of some colors:
//
//   color    R′ G′ B′      Y′    Cb    Cr
//   black    0  0  0       64   512   512
//   white    1  1  1      940   512   512
//   red      1  0  0      294   387   960
//   green    0  1  0      658   189   100
//   blue     0  0  1      116   960   476
//
// Black is not at 0, nor white at 1023: a movie leaves the codes at both ends
// free. For Cb and Cr, 512 stands for 0, no color.
//
// Chroma subsampling. An eye sees fine detail in brightness far better than in
// color. So a movie keeps Y′ for every pixel, but one Cb and one Cr for each
// block of 2 × 2 pixels. Cb and Cr together are the chroma, and keeping fewer
// of them is chroma subsampling. The kind that keeps one for each 2 × 2 block
// is named 4:2:0. A picture of 4 × 2 pixels has 8 numbers Y′, 2 Cb and 2 Cr:
//
//        Y′              Cb          Cr
//   ┌──┬──┬──┬──┐    ┌─────┬─────┐ ┌─────┬─────┐
//   │■ │■ │■ │■ │    │     │     │ │     │     │
//   ├──┼──┼──┼──┤    │  ■  │  ■  │ │  ■  │  ■  │
//   │■ │■ │■ │■ │    │     │     │ │     │     │
//   └──┴──┴──┴──┘    └─────┴─────┘ └─────┴─────┘
//
// Four pixels take 12 numbers as R′, G′ and B′. They take 6 here: four Y′, one
// Cb and one Cr. Half of the numbers are gone before the codec compresses
// anything, and few viewers see a difference. The blocks have to cover the
// picture, so its width and its height are even.
//
// The Cb of a block is the mean of the Cb of its four pixels, and Cr is alike.
// In a block of two red pixels and two blue ones, Cb is the mean of −0.14,
// −0.14, 0.5 and 0.5, which is 0.18. All four pixels count the same, so the
// color stands for the center of the block, and not for one of its pixels.
//
// umbra's OpenEXR files keep the color of every pixel. They are for artists who
// go on working on the image. They cut a figure out along its color edges, for
// example, and there a color spread over four pixels shows. A movie is for
// watching.
//
// The light levels. A player has to know how bright a movie gets, so that it
// can fit the movie to a screen that is less bright. umbra measures it on the
// pictures as the screen should show them, after tone mapping:
// 1. The light level of a pixel is the greatest of its red, green and blue, as
//    light in cd/m². PQ never falls: a greater signal always stands for more
//    light. So the greatest signal of the three gives the light level, and only
//    that one has to be decoded.
// 2. The light level of a picture is the mean over all its pixels. The black
//    around a data window counts too.
// 3. MaxCLL is the light level of the brightest pixel of the whole movie.
//    MaxFALL is the light level of the brightest picture.
//
// For example, take a movie of two pictures, of two pixels each:
//
//   picture    light levels of its pixels    mean
//   1          1000 and 100 cd/m²            550
//   2          100 and 100 cd/m²             100
//
// Its MaxCLL is 1000 cd/m², and its MaxFALL 550 cd/m². The movie stores both as
// whole numbers, so umbra rounds them to the nearest one.
//
// The formulas. include/umbra/base/bridge/ffmpeg/movie.h gives the ones for PQ,
// Y′, Cb and Cr. The code D of a number E′ is, in 10 bits:
//
//   Y′        D = round((219·E′ + 16)·4)
//   Cb, Cr    D = round((224·E′ + 128)·4)
//
// Sources:
// - ITU-R BT.2100-2, "Image parameter values for high dynamic range
//   television for use in production and international programme
//   exchange", 2018; the Y′CbCr equations (table 6) and the 10-bit limited
//   range (table 9). It applies the equations to encoded R′, G′ and B′, and
//   names the result non-constant luminance.
// - SMPTE ST 2084:2014, "High Dynamic Range Electro-Optical Transfer
//   Function of Mastering Reference Displays",
//   DOI 10.5594/SMPTE.ST2084.2014; the function that decodes a signal into
//   luminance (section 5).
// - CTA-861.3-A, "HDR Static Metadata Extensions", Consumer Technology
//   Association, 2016; the computation of MaxCLL and MaxFALL (annex P).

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

// The light that the PQ signal `signal` stands for, from 0 to 10000 cd/m². A
// signal below 0 counts as 0, and one above 1 as 1.
[[nodiscard]] base::quantity::Nits<float> PqDecode(float signal);

// A picture as the movie stores it: three planes, which are grids of codes. Y′
// has one code for each pixel. Cb and Cr have one for each block of 2 × 2
// pixels. The rows run from the top, and each row from the left. The caller
// keeps one YCbCrPicture for all the pictures of a movie, so its memory is
// allocated once.
struct YCbCrPicture {
  // Y′: width × height codes, from 64 (black) to 940 (white).
  std::vector<std::uint16_t> y;
  // Cb: (width / 2) × (height / 2) codes, from 64 to 960. 512 is no color.
  std::vector<std::uint16_t> cb;
  // Cr: the same shape and range as Cb.
  std::vector<std::uint16_t> cr;

  // The three planes, as Movie::Append takes them. The view is good until the
  // planes change.
  [[nodiscard]] base::bridge::ffmpeg::Picture View() const UMBRA_LIFETIMEBOUND {
    return {.y = y, .cb = cb, .cr = cr};
  }
};

// Turns the picture `signal` into the codes that a movie stores, in `planes`.
// It gives the planes the size that the picture needs.
// - `signal` holds R′, G′ and B′ for each pixel, in BT.2020 and encoded with
//   PQ. The pixels follow one another, row by row from the top.
// - `size` is the picture's width, then its height. Both are even and above 0.
//
// A number below 0 counts as 0, one above 1 as 1, and a NaN, which is not a
// number, as 0.
void ToYCbCr420(std::span<const std::array<float, 3>> signal,
                std::array<std::int32_t, 2> size, YCbCrPicture& planes);

// Measures MaxCLL and MaxFALL over the pictures of a movie, one picture at a
// time. It keeps two numbers, and none of the pictures.
class LightLevels {
 public:
  // Measures one more picture. `signal` holds R′, G′ and B′ for each pixel,
  // encoded with PQ. Add brings them into [0, 1] as ToYCbCr420 does. A picture
  // without pixels changes nothing.
  void Add(std::span<const std::array<float, 3>> signal);

  // MaxCLL and MaxFALL of the pictures so far, rounded to whole cd/m². Both are
  // 0 before the first picture.
  [[nodiscard]] base::bridge::ffmpeg::ContentLightLevel Measured() const;

 private:
  // The greatest light level of a pixel so far.
  base::quantity::Nits<double> max_content_;
  // The greatest light level of a picture so far: the mean over its pixels.
  base::quantity::Nits<double> max_frame_average_;
};

}  // namespace umbra::movie

UMBRA_ASSUME_NONNULL_END
