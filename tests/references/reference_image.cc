// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Reading, writing and comparing reference images; the rule and the
// reference's file are explained in reference_image.h.
//
// How a render is compared with its reference:
//   1. Every channel of the reference must be in the render, and every
//      channel of the render in the reference, matched by name: OpenEXR
//      keeps a file's channels sorted by name, so their order says nothing.
//   2. The resolutions, then the data windows, must be the same.
//   3. Each value of each pixel is compared under the tolerance; a pixel
//      fails when any of its values does, and differs when any is not
//      equal. The greatest |r − e| is kept with its pixel and channel.
// OpenImageIO's ImageBufAlgo::compare is not used: it fails a value only
// when its error exceeds both the absolute threshold and the relative one,
// relative to the mean of the two values, and its greatest error need not
// be at a failing pixel; the rule here sums the two tolerances, relative to
// the reference alone.
//
// How a reference is written: a spec of the data window and the display
// window, the channels with their formats, ZIP compression, and a fixed
// date, since OpenImageIO stamps the current date on a file that has none;
// then every pixel, as floats, which OpenImageIO stores in each channel's
// format.
//
// OpenImageIO reads and writes on the calling thread alone. Its own thread
// pool hands each task to a worker through a spin lock in
// libOpenImageIO_Util, which is not instrumented, so under the tsan preset
// ThreadSanitizer does not see the handoff and reports the task's promise as
// a race (issue 818). A test reads or writes an image a few times, so one
// thread costs nothing that matters.

#include "reference_image.h"

#include <OpenImageIO/imageio.h>
#include <OpenImageIO/typedesc.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <limits>
#include <memory>
#include <ranges>
#include <string>
#include <vector>

namespace umbra::references {
namespace {

// The date a reference carries: none that would change between two writes.
// OpenImageIO writes the date of the moment into a file that has none.
constexpr const char* kFixedDate = "";

// The index of the channel `name` among `channels`, or channels' size when
// it is not one of them.
std::size_t IndexOf(const std::vector<std::string>& channels,
                    const std::string& name) {
  return static_cast<std::size_t>(std::ranges::find(channels, name) -
                                  channels.begin());
}

// The first channel of `channels` that `others` lacks, or an empty string.
std::string FirstMissing(const std::vector<std::string>& channels,
                         const std::vector<std::string>& others) {
  for (const std::string& name : channels) {
    if (IndexOf(others, name) == others.size()) {
      return name;
    }
  }
  return {};
}

// Whether OpenImageIO took the setting that keeps its work on the calling
// thread (see the top of this file), set once for the process.
bool IsSingleThreaded() {
  static const bool kSingleThreaded = OIIO::attribute("threads", 1);
  return kSingleThreaded;
}

// A width and height as "W×H".
std::string SizeOf(const std::array<int, 2>& size) {
  return std::format("{}×{}", size[0], size[1]);
}

// Why `rendered` and `reference` cannot be compared pixel by pixel, or an
// empty string when they can.
std::string MismatchOf(const Image& rendered, const Image& reference) {
  if (const std::string missing =
          FirstMissing(reference.channels, rendered.channels);
      !missing.empty()) {
    return std::format("the render lacks the reference's channel {}", missing);
  }
  if (const std::string extra =
          FirstMissing(rendered.channels, reference.channels);
      !extra.empty()) {
    return std::format("the render has a channel the reference lacks, {}",
                       extra);
  }
  if (rendered.resolution != reference.resolution) {
    return std::format("the render's resolution is {}, the reference's {}",
                       SizeOf(rendered.resolution),
                       SizeOf(reference.resolution));
  }
  if (rendered.data_origin != reference.data_origin ||
      rendered.data_size != reference.data_size) {
    return std::format(
        "the render's data window is {} at ({}, {}), the reference's {} at "
        "({}, {})",
        SizeOf(rendered.data_size), rendered.data_origin[0],
        rendered.data_origin[1], SizeOf(reference.data_size),
        reference.data_origin[0], reference.data_origin[1]);
  }
  return {};
}

// For each channel of `reference`, its column among the channels of
// `rendered`, which has all of them.
std::vector<std::size_t> ColumnsOf(const Image& rendered,
                                   const Image& reference) {
  std::vector<std::size_t> columns;
  columns.reserve(reference.channels.size());
  for (const std::string& name : reference.channels) {
    columns.push_back(IndexOf(rendered.channels, name));
  }
  return columns;
}

// |r − e|, or infinity when they are not both finite and not the same
// non-finite value: a NaN against a NaN, or an infinity against the same
// infinity, is no difference.
double ErrorOf(float rendered, float expected) {
  if (std::isfinite(rendered) && std::isfinite(expected)) {
    return std::abs(static_cast<double>(rendered) -
                    static_cast<double>(expected));
  }
  const bool same = (std::isnan(rendered) && std::isnan(expected)) ||
                    (std::isinf(rendered) && rendered == expected);
  return same ? 0.0 : std::numeric_limits<double>::infinity();
}

}  // namespace

std::expected<Image, std::string> ReadImage(const std::filesystem::path& path) {
  if (!IsSingleThreaded()) {
    return std::unexpected(
        std::format("cannot set OpenImageIO's threads: {}", OIIO::geterror()));
  }
  auto input = OIIO::ImageInput::open(path.string());
  if (!input) {
    return std::unexpected(
        std::format("cannot open {}: {}", path.string(), OIIO::geterror()));
  }
  const OIIO::ImageSpec& spec = input->spec();
  Image image{
      .resolution = {spec.full_width, spec.full_height},
      .data_origin = {spec.x, spec.y},
      .data_size = {spec.width, spec.height},
      .channels = spec.channelnames,
      .formats = {},
      .pixels = {},
  };
  for (int channel = 0; channel < spec.nchannels; ++channel) {
    image.formats.push_back(spec.channelformat(channel));
  }
  image.pixels.resize(spec.image_pixels() *
                      static_cast<std::size_t>(spec.nchannels));
  if (!input->read_image(0, 0, 0, spec.nchannels, OIIO::TypeFloat,
                         image.pixels.data())) {
    return std::unexpected(
        std::format("cannot read {}: {}", path.string(), input->geterror()));
  }
  return image;
}

std::expected<void, std::string> WriteImage(const Image& image,
                                            const std::filesystem::path& path) {
  if (!IsSingleThreaded()) {
    return std::unexpected(
        std::format("cannot set OpenImageIO's threads: {}", OIIO::geterror()));
  }
  OIIO::ImageSpec spec(image.data_size[0], image.data_size[1],
                       static_cast<int>(image.channels.size()),
                       OIIO::TypeFloat);
  spec.x = image.data_origin[0];
  spec.y = image.data_origin[1];
  spec.full_x = 0;
  spec.full_y = 0;
  spec.full_width = image.resolution[0];
  spec.full_height = image.resolution[1];
  spec.channelnames = image.channels;
  spec.channelformats = image.formats;
  spec.attribute("compression", "zip");
  spec.attribute("DateTime", kFixedDate);
  auto output = OIIO::ImageOutput::create(path.string());
  if (!output || !output->open(path.string(), spec) ||
      !output->write_image(OIIO::TypeFloat, image.pixels.data()) ||
      !output->close()) {
    return std::unexpected(
        std::format("cannot write {}: {}", path.string(),
                    output ? output->geterror() : OIIO::geterror()));
  }
  return {};
}

Verdict Compare(const Image& rendered, const Image& reference,
                Tolerance tolerance) {
  Verdict verdict;
  verdict.mismatch = MismatchOf(rendered, reference);
  if (!verdict.mismatch.empty()) {
    return verdict;
  }
  const std::vector<std::size_t> columns = ColumnsOf(rendered, reference);
  const std::size_t channels = reference.channels.size();
  const std::size_t width = static_cast<std::size_t>(reference.data_size[0]);
  verdict.pixels = channels == 0 ? 0 : reference.pixels.size() / channels;
  for (std::size_t pixel = 0; pixel < verdict.pixels; ++pixel) {
    bool fails = false;
    bool differs = false;
    for (std::size_t channel = 0; channel < channels; ++channel) {
      const float expected = reference.pixels[(pixel * channels) + channel];
      const float value =
          rendered.pixels[(pixel * channels) + columns[channel]];
      const double error = ErrorOf(value, expected);
      differs = differs || error > 0.0;
      const double bound = static_cast<double>(tolerance.absolute) +
                           (static_cast<double>(tolerance.relative) *
                            std::abs(static_cast<double>(expected)));
      fails = fails || error > bound;
      if (error > verdict.greatest_error) {
        verdict.greatest_error = error;
        verdict.greatest_at = {
            reference.data_origin[0] + static_cast<int>(pixel % width),
            reference.data_origin[1] + static_cast<int>(pixel / width)};
        verdict.greatest_channel = reference.channels[channel];
      }
    }
    verdict.failing_pixels += fails ? 1 : 0;
    verdict.differing_pixels += differs ? 1 : 0;
  }
  return verdict;
}

Image Difference(const Image& rendered, const Image& reference) {
  Image difference = reference;
  difference.formats.assign(reference.channels.size(), OIIO::TypeFloat);
  const std::vector<std::size_t> columns = ColumnsOf(rendered, reference);
  const std::size_t channels = reference.channels.size();
  for (std::size_t index = 0; index < difference.pixels.size(); ++index) {
    const std::size_t pixel = index / channels;
    const std::size_t channel = index % channels;
    difference.pixels[index] = static_cast<float>(
        ErrorOf(rendered.pixels[(pixel * channels) + columns[channel]],
                reference.pixels[index]));
  }
  return difference;
}

std::string Describe(const Verdict& verdict) {
  if (!verdict.mismatch.empty()) {
    return verdict.mismatch;
  }
  return std::format(
      "{} of {} pixels beyond the tolerance; the greatest error, {:.9g} in "
      "{}, at pixel ({}, {}); {} pixels differ at all",
      verdict.failing_pixels, verdict.pixels, verdict.greatest_error,
      verdict.greatest_channel.empty() ? "no channel"
                                       : verdict.greatest_channel,
      verdict.greatest_at[0], verdict.greatest_at[1], verdict.differing_pixels);
}

}  // namespace umbra::references
