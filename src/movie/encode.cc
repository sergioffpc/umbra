// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How ReadSequence checks the frames of a movie, and how Encode makes the
// movie. include/umbra/movie/encode.h explains both.
//
// How ReadSequence reads a sequence:
// 1. Read the header of every file, in the order given. Check that it has a
//    frame and a rate, and that its picture has an even width and height. Check
//    that its rate, its display window and its pixel aspect ratio are those of
//    the first file.
// 2. Check that every file has the layer, with the channels R, G and B.
// 3. Sort the files by time code.
// 4. Take the least gap between two neighbors as the spacing. Two files at the
//    same time code are an error.
// 5. Count how many spacings after the first file each file lies. Each count
//    must be a whole number, within a small tolerance. Among the whole numbers
//    from 0 to the last count, each one that no file has is a missing frame.
//    The files 1, 2, 5 and 7 have the counts 0, 1, 4 and 6, so the counts 2, 3
//    and 5 are missing: the frames 3, 4 and 6.
// 6. Divide the rate by the spacing, both as fractions of whole numbers. The
//    spacing is a double, so LastConvergent finds the fraction that it stands
//    for. The pixel aspect ratio of the movie is found in the same way.
//
// How Encode makes a movie:
// 1. Check that OpenColorIO's config has the display and the view, before any
//    frame is read. A conversion of no pixels checks it.
// 2. Measure. Read each frame, place it in its display window, convert it to
//    the PQ signal of the display, and measure its light levels.
// 3. Encode. Open the movie with the levels of step 2. Read, place and convert
//    each frame again. Turn it into Y′CbCr 4:2:0, and append it to the movie.
// 4. Finish the movie, which gives it its name in place of the temporary one.
//
// Before each frame of either pass, Encode looks at its stop token. Once a stop
// is requested, it reads no more frames. In the second pass, it destroys the
// movie unfinished, which removes the temporary file.

#include "umbra/movie/encode.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <numeric>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/bridge/ffmpeg/movie.h"
#include "umbra/base/bridge/ocio/ocio.h"
#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/rational.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/movie/hdr10.h"

namespace umbra::movie {
namespace {

using ::umbra::base::bridge::oiio::ExrHeader;
using ::umbra::base::bridge::oiio::ExrHeaderLayer;
using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::quantity::Rational;

// The greatest denominator of a fraction that stands for a decimal: a pixel
// aspect ratio, or the time codes between two frames. People write short
// decimals there, and 1000 holds any decimal of up to three places: 0.125 is
// 125/1000, or 1/8.
constexpr std::int64_t kMaxDenominator = 1000;

// How far a number may be from what it is taken for, since doubles round:
// - A decimal may differ from its fraction by one millionth of itself.
// - The count of spacings from the first frame to another may differ from a
//   whole number by one millionth of the count plus 1.
// - Two frames no more than one millionth of a time code apart are the same.
//
// umbra rounds the time codes it renders to 10⁻⁹
// (include/umbra/coordinator/directory/frames.h), far
// below one millionth. The frames of a render lie far more than that apart.
constexpr double kTolerance = 1e-6;

// The most missing frames an error lists. The error counts the rest.
constexpr std::size_t kMissingListed = 20;

// The mastering display, the screen that the movie is made for, as kView has
// it (include/umbra/base/bridge/ffmpeg/movie.h). Its red, green and blue are
// those of P3, in that order, and its white is D65. Each is a chromaticity, a
// color without its brightness. Its light goes from 0.0001 to 1000 cd/m².
const base::bridge::ffmpeg::MasteringDisplay kMasteringDisplay{
    .primaries =
        {
            base::bridge::ffmpeg::Chromaticity{.x = 0.680, .y = 0.320},
            base::bridge::ffmpeg::Chromaticity{.x = 0.265, .y = 0.690},
            base::bridge::ffmpeg::Chromaticity{.x = 0.150, .y = 0.060},
        },
    .white_point = {.x = 0.3127, .y = 0.3290},
    .min_luminance = base::quantity::Nits<double>(0.0001),
    .max_luminance = base::quantity::Nits<double>(1000.0),
};

// The text of `time_code`, as umbra names the frame at it: "12", or "12.5".
std::string FrameText(base::quantity::TimeCode time_code) {
  return base::quantity::DecimalText(time_code);
}

// The text of `spacing`, the time codes between two frames, as a bare
// number: "1", or "0.5".
std::string SpacingText(base::quantity::TimeCodeInterval spacing) {
  return base::quantity::DecimalText(spacing);
}

// A fraction of two whole numbers, which may have a common divisor. Its terms
// have 64 bits, so that a product of two terms of 32 bits fits.
struct Fraction {
  // The number above the line. It is above 0 in a fraction that RatioOf gives.
  std::int64_t numerator = 0;
  // The number below the line. It is above 0, except in the 1/0 that
  // LastConvergent starts from.
  std::int64_t denominator = 1;
};

// A fraction close to `value`, which is above 0, with a denominator of at most
// kMaxDenominator. A double cannot hold a decimal such as 2.4 exactly. It holds
// a binary number very close to it. LastConvergent finds the 12/5 that was
// meant.
//
// The method is the continued fraction of the value. Take 2.4:
// 1. Its whole part is 2, and 0.4 is left. The first guess is 2.
// 2. 0.4 is 1 / 2.5. The whole part of 2.5 is 2, and 0.5 is left. The second
//    guess is 2 + 1/2 = 5/2.
// 3. 0.5 is 1 / 2, and nothing is left. The third guess is
//    2 + 1/(2 + 1/2) = 12/5, which is 2.4.
//
// The guesses are the convergents. Each is closer to the value than the one
// before, and has a denominator at least as large. LastConvergent stops when no
// more than kTolerance is left, or when the next denominator would pass
// kMaxDenominator. It returns the last guess, or 1/0 when the value is above
// 2³¹ − 1.
//
// A guess h/k follows from the whole part a of its step and from the two
// guesses before it: h₁/k₁, the last one, and h₂/k₂, the one before that. The
// first step takes 1/0 as h₁/k₁, and 0/1 as h₂/k₂:
//
//   h/k = (a·h₁ + h₂) / (a·k₁ + k₂)
Fraction LastConvergent(double value) {
  Fraction current{.numerator = 1, .denominator = 0};
  Fraction previous{.numerator = 0, .denominator = 1};
  double rest = value;
  constexpr int kMaxTerms = 64;
  constexpr auto kMaxTerm =
      static_cast<double>(std::numeric_limits<std::int32_t>::max());
  for (int term = 0; term < kMaxTerms; ++term) {
    const double whole = std::floor(rest);
    if (whole > kMaxTerm) {
      break;
    }
    const auto part = static_cast<std::int64_t>(whole);
    const Fraction next{
        .numerator = (part * current.numerator) + previous.numerator,
        .denominator = (part * current.denominator) + previous.denominator,
    };
    if (next.denominator > kMaxDenominator) {
      break;
    }
    previous = std::exchange(current, next);
    const double fraction = rest - whole;
    if (fraction <= kTolerance) {
      break;
    }
    rest = 1.0 / fraction;
  }
  return current;
}

// The fraction of LastConvergent for `value`, which is above 0. Gives none when
// the fraction is 0, or differs from `value` by more than one millionth of it
// (kTolerance).
std::optional<Fraction> RatioOf(double value) {
  const Fraction ratio = LastConvergent(value);
  if (ratio.denominator == 0 || ratio.numerator <= 0) {
    return std::nullopt;
  }
  const double close = static_cast<double>(ratio.numerator) /
                       static_cast<double>(ratio.denominator);
  if (std::abs(close - value) > kTolerance * value) {
    return std::nullopt;
  }
  return ratio;
}

// `fraction` without its common divisors, so 48/2 gives 24/1. Gives none when a
// term is still too large for a Rational, whose terms have 32 bits. Both terms
// of `fraction` are above 0.
std::optional<Rational> Reduced(Fraction fraction) {
  const std::int64_t divisor =
      std::gcd(fraction.numerator, fraction.denominator);
  const std::int64_t top = fraction.numerator / divisor;
  const std::int64_t bottom = fraction.denominator / divisor;
  constexpr std::int64_t kMax = std::numeric_limits<std::int32_t>::max();
  if (top > kMax || bottom > kMax) {
    return std::nullopt;
  }
  return Rational(static_cast<std::int32_t>(top),
                  static_cast<std::int32_t>(bottom));
}

// A usage error about `file`: "'<file>' <what>".
Error Refused(std::string_view file, std::string_view what) {
  return {ErrorCode::kInvalidArgument, std::format("'{}' {}", file, what)};
}

// A file of the sequence, with what its header says.
struct Frame {
  // Its path.
  std::string file;
  // Its header.
  ExrHeader header;
  // Its position on the timeline of the scene, from its frame attribute.
  base::quantity::TimeCode time_code{0.0};
  // The time codes per second of the scene, from its framesPerSecond attribute.
  Rational rate;
};

// Checks that `frame` has the rate, the display window and the pixel aspect
// ratio of `first`. The error gives the two values that differ.
std::expected<void, Error> CheckLike(const Frame& frame, const Frame& first) {
  if (frame.rate != first.rate) {
    return std::unexpected(
        Refused(frame.file,
                std::format("is at {}/{} frames per second, '{}' at {}/{}",
                            frame.rate.Numerator(), frame.rate.Denominator(),
                            first.file, first.rate.Numerator(),
                            first.rate.Denominator())));
  }
  const ExrHeader& header = frame.header;
  if (header.display_origin != first.header.display_origin ||
      header.display_size != first.header.display_size) {
    return std::unexpected(Refused(
        frame.file,
        std::format("has a display window of {}×{}, '{}' of {}×{}",
                    header.display_size.at(0), header.display_size.at(1),
                    first.file, first.header.display_size.at(0),
                    first.header.display_size.at(1))));
  }
  if (std::bit_cast<std::uint32_t>(header.pixel_aspect_ratio) !=
      std::bit_cast<std::uint32_t>(first.header.pixel_aspect_ratio)) {
    return std::unexpected(Refused(
        frame.file, std::format("has a pixel aspect ratio of {}, '{}' of {}",
                                header.pixel_aspect_ratio, first.file,
                                first.header.pixel_aspect_ratio)));
  }
  return {};
}

// Checks that the display window of `frame`, the movie's picture, has an
// even width and height. The movie keeps one color for each block of 2 × 2
// pixels, and the blocks have to cover the picture
// (include/umbra/movie/hdr10.h).
std::expected<void, Error> CheckEven(const Frame& frame) {
  const std::array<std::int32_t, 2> size = frame.header.display_size;
  if (size.at(0) <= 0 || size.at(1) <= 0 || size.at(0) % 2 != 0 ||
      size.at(1) % 2 != 0) {
    return std::unexpected(
        Refused(frame.file,
                std::format("is {}×{}: a movie's width and height must be even",
                            size.at(0), size.at(1))));
  }
  return {};
}

// The frame of `file`, whose header is `header`. Fails when the header has
// no frame or no rate.
std::expected<Frame, Error> FrameOf(const std::string& file, ExrHeader header) {
  if (!header.time_code.has_value()) {
    return std::unexpected(
        Refused(file, "has no frame attribute: it is no frame of a sequence"));
  }
  if (!header.frames_per_second.has_value()) {
    return std::unexpected(
        Refused(file,
                "has no framesPerSecond attribute: umbra writes it when the "
                "stage's timeCodesPerSecond is a frame rate, since a version "
                "that encodes movies"));
  }
  const base::quantity::TimeCode time_code = *header.time_code;
  const Rational rate = *header.frames_per_second;
  return Frame{
      .file = file,
      .header = std::move(header),
      .time_code = time_code,
      .rate = rate,
  };
}

// The frames of `files`, with their headers, in the order given. Each has an
// even width and height, and is like the first. Fails at the first file that
// cannot be read or is refused.
std::expected<std::vector<Frame>, Error> ReadFrames(
    std::span<const std::string> files) {
  std::vector<Frame> frames;
  frames.reserve(files.size());
  for (const std::string& file : files) {
    auto frame = base::bridge::oiio::ReadExrHeader(file).and_then(
        [&file](ExrHeader header) { return FrameOf(file, std::move(header)); });
    if (!frame.has_value()) {
      return std::unexpected(frame.error());
    }
    auto checked = CheckEven(*frame).and_then([&] {
      return CheckLike(*frame, frames.empty() ? *frame : frames.front());
    });
    if (!checked.has_value()) {
      return std::unexpected(checked.error());
    }
    frames.push_back(std::move(*frame));
  }
  return frames;
}

// Checks that `layer` of the file `file` has the channels R, G and B. The error
// lists those it lacks.
std::expected<void, Error> CheckColorChannels(std::string_view file,
                                              const ExrHeaderLayer& layer) {
  constexpr std::array<std::string_view, 3> kColorChannels = {"R", "G", "B"};
  std::string list;
  std::size_t count = 0;
  for (const std::string_view channel : kColorChannels) {
    if (!std::ranges::contains(layer.channels, channel)) {
      list += std::format("{}{}", count == 0 ? "" : ", ", channel);
      ++count;
    }
  }
  if (count == 0) {
    return {};
  }
  return std::unexpected(Refused(
      file, std::format("has a layer '{}' without the {}: {}", layer.name,
                        count == 1 ? "channel" : "channels", list)));
}

// Checks that every frame of `frames` has the layer `layer`, with the channels
// R, G and B.
std::expected<void, Error> CheckLayer(std::span<const Frame> frames,
                                      std::string_view layer) {
  for (const Frame& frame : frames) {
    const auto& layers = frame.header.layers;
    const auto found = std::ranges::find(layers, layer, &ExrHeaderLayer::name);
    if (found == layers.end()) {
      return std::unexpected(
          Refused(frame.file, std::format("has no layer '{}'", layer)));
    }
    if (auto checked = CheckColorChannels(frame.file, *found);
        !checked.has_value()) {
      return std::unexpected(checked.error());
    }
  }
  return {};
}

// The usage error that lists the missing frames, or none when no frame is
// missing. The frames run from `first` to `last`, `spacing` apart. `steps`
// holds how many spacings after `first` each file lies, in increasing order.
// It starts at 0. MissingFrames counts from 0 to the last of them, and each
// number that is not in `steps` is a missing frame.
std::optional<Error> MissingFrames(std::span<const std::size_t> steps,
                                   base::quantity::TimeCode first,
                                   base::quantity::TimeCode last,
                                   base::quantity::TimeCodeInterval spacing) {
  std::string list;
  std::size_t count = 0;
  std::size_t next = 0;
  for (std::size_t index = 0; index <= steps.back(); ++index) {
    if (steps.subspan(next, 1).front() == index) {
      ++next;
      continue;
    }
    if (count < kMissingListed) {
      list += std::format(
          "{}{}", count == 0 ? "" : ", ",
          FrameText(first + (static_cast<double>(index) * spacing)));
    }
    ++count;
  }
  if (count == 0) {
    return std::nullopt;
  }
  if (count > kMissingListed) {
    list += std::format(" and {} more", count - kMissingListed);
  }
  return Error(
      ErrorCode::kInvalidArgument,
      std::format("the frames from {} to {}, every {}, lack {}: {}",
                  FrameText(first), FrameText(last), SpacingText(spacing),
                  count == 1 ? "frame" : "frames", list));
}

// Checks that `frames`, sorted by time code, lie `spacing` apart from the
// first to the last, with none missing. Two things can be wrong:
// - A frame lies between two places. The frames 1, 3 and 4.5 have a spacing of
//   1.5, so their places are 1, 2.5 and 4, and neither 3 nor 4.5 is one.
// - A place has no frame. The error lists the missing frames.
std::expected<void, Error> CheckSpacing(
    std::span<const Frame> frames, base::quantity::TimeCodeInterval spacing) {
  const base::quantity::TimeCode first = frames.front().time_code;
  std::vector<std::size_t> steps_of_frames;
  steps_of_frames.reserve(frames.size());
  for (const Frame& frame : frames) {
    const double steps = (frame.time_code - first) / spacing;
    if (std::abs(steps - std::round(steps)) > kTolerance * (1.0 + steps)) {
      return std::unexpected(Refused(
          frame.file,
          std::format("holds frame {}, which is not a whole number of {} "
                      "time codes after the first, {}: the frames are not "
                      "evenly spaced",
                      FrameText(frame.time_code), SpacingText(spacing),
                      FrameText(first))));
    }
    steps_of_frames.push_back(static_cast<std::size_t>(std::llround(steps)));
  }
  if (auto missing = MissingFrames(steps_of_frames, first,
                                   frames.back().time_code, spacing);
      missing.has_value()) {
    return std::unexpected(*missing);
  }
  return {};
}

// The spacing of `frames`, sorted by time code: the least gap between two
// neighbors, in time codes. A single frame has no neighbor, and its spacing is
// 1. Fails when two files hold the same frame.
std::expected<base::quantity::TimeCodeInterval, Error> SpacingOf(
    std::span<const Frame> frames) {
  if (frames.size() == 1) {
    return base::quantity::TimeCodeInterval(1.0);
  }
  base::quantity::TimeCodeInterval spacing(
      std::numeric_limits<double>::infinity());
  for (std::size_t index = 1; index < frames.size(); ++index) {
    const Frame& before = frames.subspan(index - 1, 1).front();
    const Frame& frame = frames.subspan(index, 1).front();
    const base::quantity::TimeCodeInterval gap =
        frame.time_code - before.time_code;
    if (gap <= base::quantity::TimeCodeInterval(kTolerance)) {
      return std::unexpected(Refused(
          frame.file, std::format("holds frame {}, as '{}' does",
                                  FrameText(frame.time_code), before.file)));
    }
    spacing = std::min(spacing, gap);
  }
  return spacing;
}

// The pictures per second of a movie whose frames lie `spacing` time codes
// apart, when `rate` time codes pass in a second. It is `rate` divided by the
// spacing. For example, at 24 per second a spacing of 1/2 gives 48. With p/q
// the fraction of the spacing:
//
//   rate / (p / q) = rate·q / p
//
// Fails when the spacing is no fraction that RatioOf finds, when the rate is
// not above 0, or when the result does not fit a Rational.
std::expected<Rational, Error> FrameRateOf(
    Rational rate, base::quantity::TimeCodeInterval spacing) {
  // The spacing p/q, as a fraction of time codes.
  const auto ratio = RatioOf(spacing.Value());
  std::optional<Rational> reduced;
  if (ratio.has_value() && rate.Numerator() > 0) {
    reduced = Reduced({
        .numerator =
            static_cast<std::int64_t>(rate.Numerator()) * ratio->denominator,
        .denominator =
            static_cast<std::int64_t>(rate.Denominator()) * ratio->numerator,
    });
  }
  if (!reduced.has_value()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("frames {} time codes apart at {}/{} time codes per "
                          "second make no frame rate a movie holds",
                          SpacingText(spacing), rate.Numerator(),
                          rate.Denominator())));
  }
  return *reduced;
}

// The width of a pixel of the movie over its height, which players call the
// sample aspect ratio. It is the pixel aspect ratio of `frame`, as a fraction.
std::expected<Rational, Error> SampleAspectRatioOf(const Frame& frame) {
  const float aspect = frame.header.pixel_aspect_ratio;
  const auto ratio = RatioOf(static_cast<double>(aspect));
  const std::optional<Rational> reduced =
      ratio.has_value() ? Reduced(*ratio) : std::nullopt;
  if (!reduced.has_value()) {
    return std::unexpected(Refused(
        frame.file,
        std::format("has a pixel aspect ratio of {}, which no movie holds",
                    aspect)));
  }
  return *reduced;
}

// The pixels of one picture, row by row from the top. Each holds a red, a green
// and a blue number: ACEScg when read, and a PQ signal once converted.
using Pixels = std::vector<std::array<float, 3>>;

// Copies one row of pixels. `source` holds the three numbers of each pixel one
// after another, and `target` takes them, one pixel each.
void CopyRow(std::span<const float> source,
             std::span<std::array<float, 3>> target) {
  for (std::size_t pixel = 0; pixel < target.size(); ++pixel) {
    const std::span<const float> rgb = source.subspan(pixel * 3, 3);
    target.subspan(pixel, 1).front() = {
        rgb.front(),
        rgb.subspan(1, 1).front(),
        rgb.back(),
    };
  }
}

// Places the rendered pixels of a frame into the whole picture. `rgb` holds the
// pixels of the data window of `header`, and `pixels` those of the display
// window of `sequence`. The picture is black where the data window does not
// reach. Rendered pixels outside the display window are left out.
void PlaceInWindow(const Sequence& sequence, const ExrHeader& header,
                   std::span<const float> rgb, Pixels& pixels) {
  std::ranges::fill(pixels, std::array{0.0F, 0.0F, 0.0F});
  const std::array<std::int32_t, 2> data = header.data_origin;
  const std::array<std::int32_t, 2> display = sequence.origin;
  // The rectangle where the two windows overlap, in the pixel coordinates of
  // the file. `right` and `bottom` are one past its last column and row.
  const std::int32_t left = std::max(data.at(0), display.at(0));
  const std::int32_t right = std::min(data.at(0) + header.data_size.at(0),
                                      display.at(0) + sequence.size.at(0));
  const std::int32_t top = std::max(data.at(1), display.at(1));
  const std::int32_t bottom = std::min(data.at(1) + header.data_size.at(1),
                                       display.at(1) + sequence.size.at(1));
  if (left >= right) {
    return;
  }
  const auto columns = static_cast<std::size_t>(right - left);
  const auto data_width = static_cast<std::size_t>(header.data_size.at(0));
  const auto display_width = static_cast<std::size_t>(sequence.size.at(0));
  for (std::int32_t row = top; row < bottom; ++row) {
    const std::size_t source =
        (static_cast<std::size_t>(row - data.at(1)) * data_width) +
        static_cast<std::size_t>(left - data.at(0));
    const std::size_t target =
        (static_cast<std::size_t>(row - display.at(1)) * display_width) +
        static_cast<std::size_t>(left - display.at(0));
    CopyRow(rgb.subspan(source * 3, columns * 3),
            std::span(pixels).subspan(target, columns));
  }
}

// Reads the frame `file` of `sequence` and makes it a picture of the movie, in
// `pixels`. It places the frame in its display window, tone-maps it through
// kView, and leaves the PQ signal of kDisplay.
std::expected<void, Error> LoadPicture(const Sequence& sequence,
                                       const std::string& file,
                                       Pixels& pixels) {
  const auto header = base::bridge::oiio::ReadExrHeader(file);
  if (!header.has_value()) {
    return std::unexpected(header.error());
  }
  const auto rgb = base::bridge::oiio::ReadExrRgb(file, sequence.layer);
  if (!rgb.has_value()) {
    return std::unexpected(rgb.error());
  }
  PlaceInWindow(sequence, *header, *rgb, pixels);
  return base::bridge::ocio::ConvertToDisplay(kDisplay, kView, pixels);
}

// The number of pixels of a picture of `sequence`.
std::size_t PixelCount(const Sequence& sequence) {
  return static_cast<std::size_t>(sequence.size.at(0)) *
         static_cast<std::size_t>(sequence.size.at(1));
}

// What the two passes of Encode share.
struct Passes {
  // One picture, which holds each frame in turn.
  Pixels pixels;
  // The time that the passes took so far.
  std::chrono::duration<double> time{};
  // The token that asks the passes to stop.
  std::stop_token stop;
};

// The first pass: measures how bright the pictures of `sequence` are. The
// progress shows the phase "Measuring <file>". Measure adds the time it took to
// the time of `passes`. It ends as Stopped once the stop token of `passes`
// asks it to stop.
std::expected<std::variant<base::bridge::ffmpeg::ContentLightLevel, Stopped>,
              Error>
Measure(const Sequence& sequence, std::string_view file, Passes& passes) {
  Pixels& pixels = passes.pixels;
  base::diagnostic::ProgressPhase phase(std::format("Measuring {}", file),
                                        "frames", sequence.files.size(),
                                        base::diagnostic::ProgressRate::kShown);
  LightLevels levels;
  for (const std::string& frame : sequence.files) {
    if (passes.stop.stop_requested()) {
      return Stopped{};
    }
    if (auto loaded = LoadPicture(sequence, frame, pixels);
        !loaded.has_value()) {
      return std::unexpected(loaded.error());
    }
    levels.Add(pixels);
    phase.Add(1);
  }
  passes.time += phase.Finish();
  return levels.Measured();
}

// The number of threads that libaom encodes on: one per hardware thread, or 1
// when the machine does not say how many it has.
std::int32_t EncoderThreads() {
  return static_cast<std::int32_t>(
      std::max(1U, std::thread::hardware_concurrency()));
}

// What the bridge has to know to open the movie of `sequence` in `file`. An
// empty `color` stands for the colors of HDR10.
base::bridge::ffmpeg::MovieSpec MovieSpecOf(
    const Sequence& sequence, std::string_view file,
    base::bridge::ffmpeg::ContentLightLevel light_level) {
  return {
      .file = file,
      .size = sequence.size,
      .sample_aspect_ratio = sequence.sample_aspect_ratio,
      .frame_rate = sequence.frame_rate,
      .color = {},
      .mastering_display = kMasteringDisplay,
      .content_light_level = light_level,
      .encoding =
          {
              .quality = kQuality,
              .speed = kSpeed,
              .threads = EncoderThreads(),
          },
  };
}

// The second pass: encodes the pictures of `sequence` into the movie `file`,
// which carries the light levels `light_level`. The progress shows the phase
// "Encoding <file>". EncodePictures adds the time it took to the time of
// `passes`. When it fails, or ends as Stopped once the stop token of `passes`
// asks it to stop, the movie is destroyed unfinished, which removes its
// temporary file.
std::expected<std::variant<base::bridge::ffmpeg::MovieWritten, Stopped>, Error>
EncodePictures(const Sequence& sequence, std::string_view file,
               base::bridge::ffmpeg::ContentLightLevel light_level,
               Passes& passes) {
  Pixels& pixels = passes.pixels;
  auto movie = base::bridge::ffmpeg::Movie::Open(
      MovieSpecOf(sequence, file, light_level));
  if (!movie.has_value()) {
    return std::unexpected(movie.error());
  }
  base::diagnostic::ProgressPhase phase(std::format("Encoding {}", file),
                                        "frames", sequence.files.size(),
                                        base::diagnostic::ProgressRate::kShown);
  YCbCrPicture planes;
  for (const std::string& frame : sequence.files) {
    if (passes.stop.stop_requested()) {
      return Stopped{};
    }
    if (auto loaded = LoadPicture(sequence, frame, pixels);
        !loaded.has_value()) {
      return std::unexpected(loaded.error());
    }
    ToYCbCr420(pixels, sequence.size, planes);
    if (auto appended = movie->Append(planes.View()); !appended.has_value()) {
      return std::unexpected(appended.error());
    }
    phase.Add(1);
  }
  auto written = movie->Finish();
  if (!written.has_value()) {
    return std::unexpected(written.error());
  }
  passes.time += phase.Finish({{.value = written->bytes, .noun = ""}});
  return *written;
}

// The sequence of `frames`, sorted by time code, that shows `layer`. Fails when
// the frames are not evenly spaced, or when the rate or the pixel aspect ratio
// is no fraction that a movie holds.
std::expected<Sequence, Error> SequenceOf(std::vector<Frame> frames,
                                          std::string layer) {
  const auto spacing = SpacingOf(frames);
  if (!spacing.has_value()) {
    return std::unexpected(spacing.error());
  }
  if (auto checked = CheckSpacing(frames, *spacing); !checked.has_value()) {
    return std::unexpected(checked.error());
  }
  const Frame& first = frames.front();
  const auto rate = FrameRateOf(first.rate, *spacing);
  if (!rate.has_value()) {
    return std::unexpected(rate.error());
  }
  const auto sample_aspect_ratio = SampleAspectRatioOf(first);
  if (!sample_aspect_ratio.has_value()) {
    return std::unexpected(sample_aspect_ratio.error());
  }
  Sequence sequence{
      .files = {},
      .layer = std::move(layer),
      .origin = first.header.display_origin,
      .size = first.header.display_size,
      .sample_aspect_ratio = *sample_aspect_ratio,
      .frame_rate = *rate,
      .first = first.time_code,
      .last = frames.back().time_code,
  };
  for (Frame& frame : frames) {
    sequence.files.push_back(std::move(frame.file));
  }
  return sequence;
}

}  // namespace

std::expected<Sequence, Error> ReadSequence(std::span<const std::string> files,
                                            std::string_view layer) {
  if (files.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument, "a movie needs frames"));
  }
  auto frames = ReadFrames(files);
  if (!frames.has_value()) {
    return std::unexpected(frames.error());
  }
  if (auto checked = CheckLayer(*frames, layer); !checked.has_value()) {
    return std::unexpected(checked.error());
  }
  std::ranges::sort(*frames, {}, &Frame::time_code);
  return SequenceOf(std::move(*frames), std::string(layer));
}

std::expected<EncodeEnd, Error> Encode(const Sequence& sequence,
                                       std::string_view file,
                                       const std::stop_token& stop) {
  if (auto checked = base::bridge::ocio::ConvertToDisplay(kDisplay, kView, {});
      !checked.has_value()) {
    return std::unexpected(checked.error());
  }
  Passes passes{
      .pixels = Pixels(PixelCount(sequence)),
      .time = {},
      .stop = stop,
  };
  Encoded encoded;
  auto light_level = Measure(sequence, file, passes);
  if (!light_level.has_value()) {
    return std::unexpected(light_level.error());
  }
  if (std::holds_alternative<Stopped>(*light_level)) {
    return Stopped{};
  }
  encoded.light_level =
      std::get<base::bridge::ffmpeg::ContentLightLevel>(*light_level);
  auto written = EncodePictures(sequence, file, encoded.light_level, passes);
  if (!written.has_value()) {
    return std::unexpected(written.error());
  }
  if (std::holds_alternative<Stopped>(*written)) {
    return Stopped{};
  }
  encoded.written = std::get<base::bridge::ffmpeg::MovieWritten>(*written);
  encoded.time = passes.time;
  return encoded;
}

}  // namespace umbra::movie
