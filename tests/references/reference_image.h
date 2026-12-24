// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The reference image, and how a render is compared with it. The reference
// tests (reference_test.cc) and the program that writes the reference images
// (write_references.cc) share this code.
//
// The problem. A change to umbra may move the picture without anyone noticing.
// A test of one property of a render, such as its brightness, does not see what
// else moved.
//
// The solution. The repository keeps a picture of each reference scene that
// someone looked at and accepted: its reference image. It is an OpenEXR file,
// tests/references/<scene>.exr, beside the scene, <scene>.usda. The release
// build of umbra renders it on the CPU device, and review accepts it. A test
// renders the scene again, and compares each value of each pixel with the
// reference image.
//
// Why a tolerance. Two correct renders of a scene are not equal to the last
// digit. Another CPU or another build rounds some results differently. So a
// value may differ a little. The question is how much:
//
// - A fixed amount does not suit every pixel. A bright pixel has larger
//   numbers, and so larger rounding errors.
// - A share of the value does not either. Near zero, a share of the value is
//   next to nothing.
//
// So the comparison allows both, added up: a fixed amount, the absolute
// tolerance, and a share of the reference image's value, the relative
// tolerance. The more light a pixel has, the more it may move:
//
//   allowed difference
//     ▲
//     │              ╱
//     │          ╱
//     │      ╱          a share of the value, on top
//     │  ╱
//     ├───────────────
//     │                 the fixed amount, for every value
//     └───────────────▶ value in the reference image
//
// For example, allow 0.25 plus half of the value. Where the reference image
// holds 4, a render may differ by up to 0.25 + 0.5 · 4 = 2.25. A pixel fails
// when any of its channels differs by more, and the render fails when any pixel
// does. With r the rendered value, e the reference image's, a the absolute
// tolerance and ρ the relative one, a value fails when
//
//   |r − e| > a + ρ·|e|
//
// None of them has a unit, as the values have none.
//
// Before any pixel is compared, the two images must have the same channels, by
// name, the same resolution and the same data window. The data window is the
// rectangle of pixels that the file holds
// (include/umbra/contract/product/image.h). Otherwise they are not pictures of
// the same thing, and no count of pixels says how they differ.
//
// The file. The same image always writes the same bytes. So writing the
// reference images again, with nothing changed, changes no file in the
// repository. The file holds its windows, its channels with their formats, and
// its pixels, compressed with ZIP, which loses nothing. It holds nothing that
// changes from one run or release to the next, such as the date or the
// software's version.

#pragma once

#include <OpenImageIO/typedesc.h>

#include <array>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <string>
#include <vector>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::references {

// The two tolerances of the per-pixel bound above, both unitless.
struct Tolerance {
  // The absolute tolerance a: the greatest difference any value may have,
  // whatever its size.
  float absolute = 0.0F;
  // The relative tolerance ρ: the greatest difference as a fraction of the
  // reference image's value. The bound adds it to the absolute tolerance.
  float relative = 0.0F;
};

// The tolerance of the reference tests. The same samples of the same scene give
// the same values, up to rounding. Two things change the rounding:
//
// - Another architecture or preset may do a multiplication and an addition as
//   one operation, rounded once instead of twice, and calls another math
//   library.
// - On another CPU, Embree, the library that finds what a ray hits, runs other
//   code: for AVX2 or for AVX-512.
//
// Rounding matters most in the distance t that a ray travels to its hit. It
// places the point that is lit. The angles at that point and its distance to
// the light follow from it. So the last bit of t changes the light of a whole
// pixel.
//
// The tolerance comes from a measurement on the Cornell box. The measurement
// moves every t that Embree reports by a few ulps, up or down at random. An ulp
// is the gap from one float to the next. Then it compares the image with its
// reference image.
//
// The absolute tolerance is for the dim pixels. With direct light alone, the
// greatest error is about 2·10⁻⁶ per ulp of t, and no sample changes surface or
// shadow. The absolute tolerance is eight times the error of one ulp, 1.6·10⁻⁵,
// rounded up to 2·10⁻⁵.
//
// The relative tolerance is for the bright pixels. A path of light that goes
// from surface to surface carries the rounding of each hit on to every hit
// after it. So a pixel's error grows with its light. The table gives the least
// relative tolerance that the moved image needs, on top of the absolute one:
//
//   ulps of t             1          4          8
//   relative tolerance    7.2·10⁻⁵   3.5·10⁻⁴   7.0·10⁻⁴
//
// The relative tolerance is eight times that of one ulp, 5.76·10⁻⁴, rounded up
// to 6·10⁻⁴.
//
// A real change of the picture is far above both. The Cornell box takes one
// sample per pixel. When that sample lands on another surface, or gains or
// loses its shadow, the pixel changes by about its whole value.
inline constexpr Tolerance kDeterministic{.absolute = 2e-5F, .relative = 6e-4F};

// An image as an OpenEXR file holds it: its windows, its channels, and its
// pixels as floats.
struct Image {
  // The width and height of the whole picture, in pixels: the render's
  // resolution. OpenEXR calls it the display window. It starts at (0, 0).
  std::array<int, 2> resolution{};
  // The data window: the rectangle of pixels that the file holds. The origin is
  // its top-left pixel, counted from the picture's. The size is its width and
  // height, in pixels.
  std::array<int, 2> data_origin{};
  std::array<int, 2> data_size{};
  // The channels' names, as "<layer>.<channel>", in the file's order.
  std::vector<std::string> channels;
  // The format each channel is stored in (half or float), in the order of
  // channels. A reference image keeps the formats of the render it is
  // written from.
  std::vector<OIIO::TypeDesc> formats;
  // Every value of the data window: pixel after pixel, row by row from the
  // top left, and each pixel's channels in the order of channels.
  std::vector<float> pixels;
};

// What a comparison of a render with its reference image finds.
struct Verdict {
  // Why the two images cannot be compared pixel by pixel. One image lacks a
  // channel, or has another resolution or data window. The mismatch is empty
  // when the images can be compared, and then the figures below hold.
  std::string mismatch;
  // The count of pixels with a value beyond the tolerance. Any such pixel
  // fails the render.
  std::size_t failing_pixels = 0;
  // The count of pixels with any value that differs at all, within the
  // tolerance or not. It shows what the tolerance absorbs.
  std::size_t differing_pixels = 0;
  // The count of pixels compared: those of the data window.
  std::size_t pixels = 0;
  // The greatest |r − e| over every value of every pixel. It is infinite
  // when a value is finite in one image and not in the other. It is also
  // infinite when the two values are different non-finite values.
  double greatest_error = 0.0;
  // Where the greatest error is: the pixel, counted from the picture's top
  // left, and the channel's name.
  std::array<int, 2> greatest_at{};
  std::string greatest_channel;

  // Whether the render matches its reference image.
  [[nodiscard]] bool Passed() const {
    return mismatch.empty() && failing_pixels == 0;
  }
};

// Reads the first part of the OpenEXR file at `path`, every channel as
// floats. On failure, the error is what OpenImageIO says.
[[nodiscard]] std::expected<Image, std::string> ReadImage(
    const std::filesystem::path& path);

// Writes `image` to `path` as a reference image, so the same image always
// gives the same bytes (see the top of this file). On failure, the error is
// what OpenImageIO says.
[[nodiscard]] std::expected<void, std::string> WriteImage(
    const Image& image, const std::filesystem::path& path);

// Compares `rendered` with `reference` under `tolerance`. It compares their
// channels, resolutions and data windows first, then every value of every
// pixel.
[[nodiscard]] Verdict Compare(const Image& rendered, const Image& reference,
                              Tolerance tolerance);

// Returns the difference of two images that Compare finds comparable. Each
// value is |r − e| as a float, in the reference image's channels. A viewer
// such as tev then shows where the render moves, and by how much.
[[nodiscard]] Image Difference(const Image& rendered, const Image& reference);

// Describes `verdict` in one sentence, for a failure message. The sentence
// gives the mismatch alone, if there is one. Otherwise it gives the count of
// failing pixels, the greatest error and where it is, and the count of pixels
// that differ at all.
[[nodiscard]] std::string Describe(const Verdict& verdict);

}  // namespace umbra::references

UMBRA_ASSUME_NONNULL_END
