// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The reference image, and how a render is compared with it. The reference
// tests (reference_test.cc) and the program that writes the reference images
// (write_references.cc) share this support.
//
// A reference image is an OpenEXR file that the repository keeps beside its
// scene: tests/references/<scene>.exr beside <scene>.usda. The release build
// of umbra renders it on the CPU device, and review accepts it.
//
// A later render of the scene matches its reference image when every value
// of every pixel matches, within a tolerance. A pixel fails when any of its
// channels breaks this bound:
//
//   |r − e| > a + ρ·|e|
//
// Here r is the rendered value and e is the reference image's value. The
// absolute tolerance a and the relative tolerance ρ are unitless, as the
// values are. The render fails when any pixel fails. For example, with
// a = 0.25 and ρ = 0.5, a value e = 4 may move by up to 2.25.
//
// Each term covers its own range of values:
//
// - The absolute term covers values near zero, where a relative bound
//   shrinks to nothing.
// - The relative term covers bright values, whose float spacing grows with
//   them.
//
// Before any pixel is compared, the two images must agree in three things:
// their channels by name, their resolution (display window) and their data
// window. Otherwise they are not the same image, and no count of pixels
// says how they differ.
//
// The same image always writes the same bytes as a reference image. The
// file holds its windows, its channels with their formats, and its pixels,
// with lossless ZIP compression. It holds no attribute that changes from one
// run or one release to the next, such as the date or the software's
// version.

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

// The tolerance of deterministic output. The same samples of the same scene
// give the same values, up to the rounding of float arithmetic. Each of these
// rounds the last bits its own way:
//
// - Another architecture or preset contracts multiplications and additions
//   differently, and calls another math library.
// - Another CPU has Embree run other kernels, AVX2 or AVX-512.
//
// The ray parameter t of a hit is where rounding matters most. It places the
// lit point. The cosines and the distance to the light follow from that
// point. So the last bit of t moves the light of a whole pixel.
//
// A measurement on the Cornell box sets the tolerance. The measurement moves
// every t that Embree reports by a few ulps, up or down at random. Then it
// compares the image with its reference image.
//
// The absolute tolerance covers the dim pixels. With direct light alone, the
// greatest error is about 2·10⁻⁶ per ulp of t. No sample changes surface or
// shadow. The absolute tolerance, 2·10⁻⁵, is eight times the error of one
// ulp, rounded up.
//
// The relative tolerance covers the bright pixels. A path that bounces carries
// the rounding of each vertex to every vertex after it. So a pixel's error
// grows with its light. The table gives the least relative tolerance that the
// moved image needs, on top of the absolute one:
//
//   ulps of t             1          4          8
//   relative tolerance    7.2·10⁻⁵   3.5·10⁻⁴   7.0·10⁻⁴
//
// The relative tolerance, 6·10⁻⁴, is eight times that of one ulp, rounded up.
//
// A change of what is rendered stays far above both tolerances. The Cornell
// box takes one sample per pixel. A sample that lands on another surface, or
// gains or loses its shadow, moves its pixel by about the pixel's whole value.
inline constexpr Tolerance kDeterministic{.absolute = 2e-5F, .relative = 6e-4F};

// An image as an OpenEXR file holds it: its windows, its channels, and its
// pixels as floats.
struct Image {
  // The display window's width and height in pixels, from (0, 0). It is the
  // render's resolution.
  std::array<int, 2> resolution{};
  // The data window: the pixels the file holds. The origin is its top-left
  // pixel, in the display window's coordinates. The size is its width and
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
  // Where the greatest error is: the pixel, in the display window's
  // coordinates, and the channel's name.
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
