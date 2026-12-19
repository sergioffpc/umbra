// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The checks of a sequence of frames, and the two passes that encode it.
// include/umbra/movie/encode.h explains both.
//
// How ReadSequence reads a sequence:
// 1. Read every file's header. Check that it has a frame and a rate, and an
//    even width and height. Check that it shares the first file's rate,
//    display window and pixel aspect ratio.
// 2. Check that every file has the layer.
// 3. Sort the files by time code. The spacing is the least gap between two
//    frames. Every frame must lie a whole number of spacings after the
//    first. The whole numbers that no file has are the missing frames.
// 4. The rate is framesPerSecond over the spacing, both exact fractions.
//    The spacing's fraction is a convergent of its continued fraction.
//
// How Encode encodes the movie:
// 1. Check that OpenColorIO's config has the display and its view.
// 2. Measure. Read each frame and place it in its display window. Convert
//    it to the display's PQ signal, and measure its light levels.
// 3. Encode. Open the movie with the levels of step 2. Convert each frame
//    again, into Y′CbCr 4:2:0, and append it to the movie.
// 4. Finish the movie, which renames it over its file.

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
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/base/bridge/ffmpeg/movie.h"
#include "umbra/base/bridge/ocio/ocio.h"
#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/movie/hdr10.h"

namespace umbra::movie {
namespace {

using ::umbra::base::bridge::ffmpeg::Rational;
using ::umbra::base::bridge::oiio::ExrHeader;
using ::umbra::base::bridge::oiio::ExrRational;
using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The greatest denominator of a ratio read from a float. The float is a
// pixel aspect ratio, or the time codes between two frames. Authored values
// are short decimals, and a denominator of 1000 holds them exactly.
constexpr std::int64_t kMaxDenominator = 1000;

// The relative distance a float may lie from the ratio taken for it. A
// frame may lie as far from its place in the sequence. The tolerance is far
// above the rounding of time codes to nanoframes. It is far below any
// spacing a render uses.
constexpr double kTolerance = 1e-6;

// The most missing frames an error lists. The error counts the rest.
constexpr std::size_t kMissingListed = 20;

// The mastering display of kView. It has P3's red, green and blue
// primaries and D65's white, as CIE 1931 xy. Its luminance runs from 0.0001
// to 1000 cd/m².
const base::bridge::ffmpeg::MasteringDisplay kMasteringDisplay{
    .primaries =
        {
            base::bridge::ffmpeg::Chromaticity{.x = 0.680, .y = 0.320},
            base::bridge::ffmpeg::Chromaticity{.x = 0.265, .y = 0.690},
            base::bridge::ffmpeg::Chromaticity{.x = 0.150, .y = 0.060},
        },
    .white_point = {.x = 0.3127, .y = 0.3290},
    .min_luminance = 0.0001,
    .max_luminance = 1000.0,
};

// The text of `time_code`, as umbra names the frame at it: "12", or "12.5".
std::string FrameText(base::quantity::TimeCode time_code) {
  return std::format("{}", time_code);
}

// The text of `spacing`, the time codes between two frames, as a bare
// number: "1", or "0.5".
std::string SpacingText(base::quantity::TimeCodeInterval spacing) {
  return std::format("{}", spacing.Value());
}

// A fraction of two integers, not reduced.
struct Fraction {
  // Above 0 once a ratio is found.
  std::int64_t numerator = 0;
  // Above 0, except in the convergent 1/0 that a continued fraction starts
  // from.
  std::int64_t denominator = 1;
};

// The last convergent of the continued fraction of `value` whose
// denominator is at most kMaxDenominator. `value` is above 0. Each
// convergent h/k follows from the two before it, h₁/k₁ and h₂/k₂, and the
// next term a of the fraction. The first two are 1/0 and 0/1:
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

// The closest ratio to `value` with a denominator of at most
// kMaxDenominator. `value` is above 0. RatioOf gives none when that ratio
// lies further than kTolerance, relative, from `value`.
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

// `fraction` reduced, when its reduced terms fit a Rational. Both terms of
// `fraction` are above 0.
std::optional<Rational> Reduced(Fraction fraction) {
  const std::int64_t divisor =
      std::gcd(fraction.numerator, fraction.denominator);
  const std::int64_t top = fraction.numerator / divisor;
  const std::int64_t bottom = fraction.denominator / divisor;
  constexpr std::int64_t kMax = std::numeric_limits<std::int32_t>::max();
  if (top > kMax || bottom > kMax) {
    return std::nullopt;
  }
  return Rational{
      .numerator = static_cast<std::int32_t>(top),
      .denominator = static_cast<std::int32_t>(bottom),
  };
}

// A usage error about `file`: "'<file>' <what>".
Error Refused(std::string_view file, std::string_view what) {
  return {ErrorCode::kInvalidArgument, std::format("'{}' {}", file, what)};
}

// A file of the sequence, with its header and the attributes that place it.
struct Frame {
  // Its path.
  std::string file;
  // Its header.
  ExrHeader header;
  // Its time code, from its frame attribute.
  base::quantity::TimeCode time_code{0.0};
  // Its framesPerSecond attribute.
  ExrRational rate;
};

// Checks that `frame` shares the rate, display window and pixel aspect
// ratio of `first`.
std::expected<void, Error> CheckLike(const Frame& frame, const Frame& first) {
  if (static_cast<std::int64_t>(frame.rate.numerator) *
          first.rate.denominator !=
      static_cast<std::int64_t>(first.rate.numerator) *
          frame.rate.denominator) {
    return std::unexpected(Refused(
        frame.file,
        std::format("is at {}/{} frames per second, '{}' at {}/{}",
                    frame.rate.numerator, frame.rate.denominator, first.file,
                    first.rate.numerator, first.rate.denominator)));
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
// even width and height. 4:2:0 needs both even.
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
  const ExrRational rate = *header.frames_per_second;
  return Frame{
      .file = file,
      .header = std::move(header),
      .time_code = time_code,
      .rate = rate,
  };
}

// The frames of `files`, with their headers, in the order given. CheckEven
// checks each frame, and CheckLike checks it against the first.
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

// Whether `header` has the layer `layer`.
bool HasLayer(const ExrHeader& header, std::string_view layer) {
  return std::ranges::find(header.layers, layer) != header.layers.end();
}

// Checks that every frame of `frames` has the layer `layer`.
std::expected<void, Error> CheckLayer(std::span<const Frame> frames,
                                      std::string_view layer) {
  for (const Frame& frame : frames) {
    if (!HasLayer(frame.header, layer)) {
      return std::unexpected(
          Refused(frame.file, std::format("has no layer '{}'", layer)));
    }
  }
  return {};
}

// The usage error that lists the missing frames, or none when no frame is
// missing. The frames run from `first` to `last`, `spacing` apart. `steps`
// holds, sorted, how many spacings after `first` each present frame lies.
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
// first to the last, with none missing. Fails when a frame lies off that
// grid, or lists the missing frames.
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

// The time codes between two frames of `frames`, sorted by time code. The
// spacing is the least gap between two frames, or 1 for a single frame.
// Fails when two files hold the same frame.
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

// The pictures per second of frames `spacing` time codes apart, at `rate`
// time codes per second. With p/q the ratio of the spacing:
//
//   rate / (p / q) = rate·q / p
std::expected<Rational, Error> FrameRateOf(
    ExrRational rate, base::quantity::TimeCodeInterval spacing) {
  // The spacing as a number of time codes, which the ratio is fitted to.
  const auto ratio = RatioOf(spacing.Value());
  std::optional<Rational> reduced;
  if (ratio.has_value() && rate.numerator > 0) {
    reduced = Reduced({
        .numerator =
            static_cast<std::int64_t>(rate.numerator) * ratio->denominator,
        .denominator =
            static_cast<std::int64_t>(rate.denominator) * ratio->numerator,
    });
  }
  if (!reduced.has_value()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("frames {} time codes apart at {}/{} time codes per "
                    "second make no frame rate a movie holds",
                    SpacingText(spacing), rate.numerator, rate.denominator)));
  }
  return *reduced;
}

// The sample aspect ratio of the movie of `frame`. It is the frame's pixel
// aspect ratio, as an exact fraction.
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

// The pixels of a picture of a sequence, which LoadPicture converts in
// place.
using Pixels = std::vector<std::array<float, 3>>;

// Copies `source`, RGB triples, into `target`, one pixel per triple.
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

// Places `rgb`, the pixels of the data window of `header`, into `pixels`,
// the display window of `sequence`. The pixels the data window does not
// reach are black.
void PlaceInWindow(const Sequence& sequence, const ExrHeader& header,
                   std::span<const float> rgb, Pixels& pixels) {
  std::ranges::fill(pixels, std::array{0.0F, 0.0F, 0.0F});
  const std::array<std::int32_t, 2> data = header.data_origin;
  const std::array<std::int32_t, 2> display = sequence.origin;
  // The overlap of the two windows, in the frame's pixel coordinates.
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

// Reads `file`, a frame of `sequence`, into `pixels`, its display window.
// Converts the pixels to the PQ signal of kDisplay through kView.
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

// The first pass, which measures the light levels of every picture of
// `sequence`. Measure reads each picture into `pixels`. It runs as the
// phase "Measuring <file>", and adds the phase's time to `time`.
std::expected<base::bridge::ffmpeg::ContentLightLevel, Error> Measure(
    const Sequence& sequence, std::string_view file, Pixels& pixels,
    std::chrono::duration<double>& time) {
  base::diagnostic::ProgressPhase phase(std::format("Measuring {}", file),
                                        "frames", sequence.files.size(),
                                        base::diagnostic::ProgressRate::kShown);
  LightLevels levels;
  for (const std::string& frame : sequence.files) {
    if (auto loaded = LoadPicture(sequence, frame, pixels);
        !loaded.has_value()) {
      return std::unexpected(loaded.error());
    }
    levels.Add(pixels);
    phase.Add(1);
  }
  time += phase.Finish();
  return levels.Measured();
}

// The threads libaom encodes on, one per hardware thread.
std::int32_t EncoderThreads() {
  return static_cast<std::int32_t>(
      std::max(1U, std::thread::hardware_concurrency()));
}

// The movie of `sequence` in `file`, with the light levels `light_level`.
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

// The second pass, which encodes every picture of `sequence` into the movie
// `file`. The movie carries the levels `light_level`. EncodePictures reads
// each picture into `pixels`. It runs as the phase "Encoding <file>", and
// adds the phase's time to `time`.
std::expected<base::bridge::ffmpeg::MovieWritten, Error> EncodePictures(
    const Sequence& sequence, std::string_view file,
    base::bridge::ffmpeg::ContentLightLevel light_level, Pixels& pixels,
    std::chrono::duration<double>& time) {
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
  time += phase.Finish({
      {
          .value = written->bytes,
          .noun = "",
          .unit = base::diagnostic::SizeUnit::kBytes,
      },
  });
  return written;
}

// The sequence of `frames`, sorted by time code, that shows `layer`.
// SequenceOf checks the spacing, the rate and the pixel aspect ratio.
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

std::expected<Encoded, Error> Encode(const Sequence& sequence,
                                     std::string_view file) {
  if (auto checked = base::bridge::ocio::ConvertToDisplay(kDisplay, kView, {});
      !checked.has_value()) {
    return std::unexpected(checked.error());
  }
  Pixels pixels(PixelCount(sequence));
  Encoded encoded;
  auto light_level = Measure(sequence, file, pixels, encoded.time);
  if (!light_level.has_value()) {
    return std::unexpected(light_level.error());
  }
  encoded.light_level = *light_level;
  auto written =
      EncodePictures(sequence, file, *light_level, pixels, encoded.time);
  if (!written.has_value()) {
    return std::unexpected(written.error());
  }
  encoded.written = *written;
  return encoded;
}

}  // namespace umbra::movie
