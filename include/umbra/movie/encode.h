// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The encoding of a sequence of umbra's OpenEXR frames into one HDR10 AV1
// movie (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md): which
// files make a sequence, at what rate it plays, and the two passes over its
// frames. What the movie's signal is, and how it is computed, is explained
// in include/umbra/movie/hdr10.h; the codec and the container in
// include/umbra/ext/ffmpeg/movie.h.
//
// A sequence is the frames of one render product: one OpenEXR file per
// frame, each with the `frame` it was rendered at, a time code, and the
// stage's rate, `framesPerSecond`, time codes per second (see
// apps/umbra/product_file.h). The movie shows one picture per file, so its
// rate is framesPerSecond over the time codes between two files: frames
// rendered with --step=2 from a stage of 24 time codes per second play at
// 12 pictures per second, so that the movie lasts as long as the animation.
// The files must be evenly spaced; a gap is a frame missing, not a pause.
//
// A picture is the display window of its file, the image as framed; the
// data window, where the pixels were rendered, may cover less of it, and the
// rest is black. Each picture goes from ACEScg through OpenColorIO's display
// kDisplay and its view kView, which tone-map it to at most 1000 cd/m² in
// P3-D65 and encode it with PQ in BT.2020's primaries.
//
// The movie's static metadata has to be in its header, written before the
// first picture, yet MaxCLL and MaxFALL are only known once every picture
// is seen. So the frames are read twice: a first pass measures the light
// levels, a second converts and encodes. The pictures are converted again
// rather than kept, so that a long movie needs the memory of one picture,
// not of all.
//
// The encoder runs at constant quality, kQuality, with the search effort
// kSpeed, on every hardware thread: values fixed for every movie, at which
// artifacts do not show on renders, and with no option to change them.

#ifndef UMBRA_MOVIE_ENCODE_H_
#define UMBRA_MOVIE_ENCODE_H_

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/ext/ffmpeg/movie.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::movie {

// The OpenColorIO display a movie is encoded for: BT.2020 primaries and the
// PQ transfer, HDR10's signal.
inline constexpr std::string_view kDisplay = "Rec.2100-PQ - Display";

// The view of kDisplay a movie is rendered through: ACES 2.0's output
// transform for a display of 1000 cd/m² whose gamut is P3 with a D65 white.
inline constexpr std::string_view kView = "ACES 2.0 - HDR 1000 nits (P3 D65)";

// libaom's cq-level: fine enough that a render's noise and gradients code
// without visible blocks or banding, at a fraction of the frames' size.
inline constexpr std::int32_t kQuality = 20;

// libaom's cpu-used: a search that encodes several times faster than the
// slowest, for a file a few percent larger at the same quality.
inline constexpr std::int32_t kSpeed = 6;

// The layer a movie shows by default when the frames have it: the denoised
// color, else kColorLayer.
inline constexpr std::string_view kDenoisedColorLayer = "denoisedColor";

// The layer a movie shows when the frames have no kDenoisedColorLayer.
inline constexpr std::string_view kColorLayer = "color";

// A sequence of frames, checked, ready to encode.
struct Sequence {
  // The files, in the order of their frames.
  std::vector<std::string> files;
  // The layer every file has, that the movie shows.
  std::string layer;
  // The display window shared by every file, the movie's picture: its top
  // left pixel, and its width and height, both even.
  std::array<std::int32_t, 2> origin{};
  std::array<std::int32_t, 2> size{};
  // The width of a pixel over its height, as displayed.
  ext::ffmpeg::Rational sample_aspect_ratio;
  // The pictures per second.
  ext::ffmpeg::Rational frame_rate;
};

// The sequence of `files`, the frames of one render product, in any order:
// reads their headers and checks, before anything is encoded, that each has
// `frame` and `framesPerSecond`, that they share the rate, the display
// window and the pixel aspect ratio, that the window's width and height are
// even, that their frames are distinct and evenly spaced, and that each has
// `layer`, or, when `layer` is empty, kDenoisedColorLayer or kColorLayer.
// Fails with kInvalidArgument, naming the file and what is wrong, or listing
// the frames missing between the first and the last, and with kUnavailable
// when a file cannot be read.
[[nodiscard]] std::expected<Sequence, core::Error> ReadSequence(
    std::span<const std::string> files, std::string_view layer);

// What Encode wrote.
struct Encoded {
  // The movie's file.
  ext::ffmpeg::MovieWritten written;
  // Its measured light levels.
  ext::ffmpeg::ContentLightLevel light_level;
  // The time both passes took.
  std::chrono::duration<double> time{};
};

// Encodes `sequence` into the movie `file`, an MP4, in two passes shown as
// phases of the progress (include/umbra/core/progress.h): "Measuring
// <file>", then "Encoding <file>". The movie is written into its name with
// .tmp appended and renamed over it once complete, so that a failure leaves
// nothing behind. Fails with kNotFound when the OpenColorIO config lacks
// kDisplay or kView, and with kUnavailable when a frame cannot be read or
// the movie cannot be written.
[[nodiscard]] std::expected<Encoded, core::Error> Encode(
    const Sequence& sequence, std::string_view file);

}  // namespace umbra::movie

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_MOVIE_ENCODE_H_
