// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A reference image and how a render is compared with it: the support that
// the reference tests (reference_test.cc) and the program that writes the
// references (write_references.cc) share.
//
// A reference is an OpenEXR file kept in the repository beside the scene it
// was rendered from, tests/references/<scene>.exr beside <scene>.usda: the
// image the release build of umbra renders of that scene on the CPU
// device. A later render of the scene matches it when every value of every
// pixel does, within a tolerance: a pixel fails when, in any channel,
//
//   |r − e| > a + ρ·|e|
//
// with r the rendered value, e the reference's, a the absolute tolerance and
// ρ the relative one, both unitless as the values are; the render fails when
// any pixel does. The absolute term covers values near zero, where a
// relative bound shrinks to nothing; the relative term covers bright
// values, whose float spacing grows with them. Before any pixel is
// compared, the two images must have the same channels by name, the same
// resolution (display window) and the same data window: otherwise they are
// not the same image, and no count of pixels would say how.
//
// A reference is written so that the same image always gives the same
// bytes: its windows, its channels with their formats and its pixels, ZIP
// compressed (lossless), with none of the attributes that would change from
// one run to the next or one release to the next, the date and the
// software's version among them.

#pragma once

#include <OpenImageIO/typedesc.h>

#include <array>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <string>
#include <vector>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::references {

// The two tolerances of the per-pixel rule above, unitless.
struct Tolerance {
  // a: the greatest difference any value may have, whatever its size.
  float absolute = 0.0F;
  // ρ: the greatest difference as a fraction of the reference's value,
  // added to the absolute one.
  float relative = 0.0F;
};

// The tolerance of deterministic output: the same samples of the same scene
// give the same values, up to the rounding of float arithmetic. Another
// architecture or preset contracts multiplications and additions differently
// and calls another math library. Another CPU has Embree run other kernels,
// AVX2 or AVX-512. Each rounds its last bits its own way.
//
// The distance t to a hit is where that matters most. It places the point that
// is lit, and the cosines and the distance to the light follow from the point.
// So a last bit of t moves the light of a whole pixel.
//
// The tolerance comes from a measurement on the Cornell box. Every t that
// Embree reports is moved by a few ulps, up or down at random, and the image
// is compared with its reference.
//
// The absolute tolerance covers the dim pixels. With direct light alone, the
// greatest error was about 2·10⁻⁶ per ulp of t, and no sample changed surface
// or shadow. The absolute tolerance, 2·10⁻⁵, is eight times the error of one
// ulp, rounded up.
//
// The relative tolerance covers the bright ones. A path that bounces carries
// the rounding of each of its vertices to all of the vertices after it, so a
// pixel's error grows with its light. The least relative tolerance that the
// moved image needs, over the absolute one:
//
//   ulps of t             1          4          8
//   relative tolerance    7.2·10⁻⁵   3.5·10⁻⁴   7.0·10⁻⁴
//
// The relative tolerance, 6·10⁻⁴, is eight times that of one ulp, rounded up.
//
// A change of what is rendered stays far above both. The Cornell box has one
// sample per pixel, so a sample that lands on another surface, or gains or
// loses its shadow, moves its pixel by about the pixel's whole value.
inline constexpr Tolerance kDeterministic{.absolute = 2e-5F, .relative = 6e-4F};

// An image as an OpenEXR file holds it: its windows, its channels and its
// pixels, as floats.
struct Image {
  // The display window's width and height, in pixels, from (0, 0): the
  // render's resolution.
  std::array<int, 2> resolution{};
  // The data window's top-left pixel, in the display window's coordinates,
  // and its width and height: the pixels the file holds.
  std::array<int, 2> data_origin{};
  std::array<int, 2> data_size{};
  // The channels' names, "<layer>.<channel>", in the file's order.
  std::vector<std::string> channels;
  // The format each channel is stored in (half or float), in the order of
  // channels; a reference keeps the format of the render it was written
  // from.
  std::vector<OIIO::TypeDesc> formats;
  // Every channel of each pixel of the data window, in the order of
  // channels, pixel after pixel, row by row from the top left.
  std::vector<float> pixels;
};

// What comparing a render with its reference found.
struct Verdict {
  // Why the two cannot be compared pixel by pixel: a channel one lacks, or
  // another resolution or data window; empty when they can, and then the
  // figures below hold.
  std::string mismatch;
  // The pixels with a value beyond the tolerance, which fail the render.
  std::size_t failing_pixels = 0;
  // The pixels with any value different at all, within the tolerance or
  // not: what the tolerance absorbs.
  std::size_t differing_pixels = 0;
  // The pixels compared: the data window's.
  std::size_t pixels = 0;
  // The greatest |r − e| over every value of every pixel; infinite when a
  // value is not finite in one image and finite, or another non-finite
  // value, in the other.
  double greatest_error = 0.0;
  // Where it is: the pixel, in the display window's coordinates, and the
  // channel.
  std::array<int, 2> greatest_at{};
  std::string greatest_channel;

  // Whether the render matches its reference.
  [[nodiscard]] bool Passed() const {
    return mismatch.empty() && failing_pixels == 0;
  }
};

// Reads the OpenEXR file at `path`, its first part, every channel as
// floats. Fails with what OpenImageIO said when it cannot.
[[nodiscard]] std::expected<Image, std::string> ReadImage(
    const std::filesystem::path& path);

// Writes `image` to `path` as a reference is written (see the top of this
// file): the same image always gives the same bytes. Fails with what
// OpenImageIO said when it cannot.
[[nodiscard]] std::expected<void, std::string> WriteImage(
    const Image& image, const std::filesystem::path& path);

// Compares `rendered` with `reference` under `tolerance`: their channels,
// resolutions and data windows first, then every value of every pixel.
[[nodiscard]] Verdict Compare(const Image& rendered, const Image& reference,
                              Tolerance tolerance);

// The difference of two images that Compare found comparable: each value
// |r − e|, in float, in the reference's channels, so that a viewer such as
// tev shows where and how much the render moved.
[[nodiscard]] Image Difference(const Image& rendered, const Image& reference);

// `verdict` in one sentence, for a failure message: the mismatch, or the
// count of failing pixels, the greatest error and where it is, and the
// count of pixels that differ at all.
[[nodiscard]] std::string Describe(const Verdict& verdict);

}  // namespace umbra::references

UMBRA_ASSUME_NONNULL_END
