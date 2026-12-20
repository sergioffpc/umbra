// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Encoding a sequence of umbra's OpenEXR frames into one HDR10 AV1 movie
// (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md). This file
// says which files make a sequence, at what rate it plays, and how the two
// passes over its frames work. include/umbra/movie/hdr10.h explains the
// movie's signal and how umbra computes it.
// include/umbra/base/bridge/ffmpeg/movie.h explains the codec and the
// container.
//
// A sequence is the frames of one render product, one OpenEXR file a frame.
// Each file holds the `frame` it was rendered at, a time code. Each also
// holds the stage's rate, `framesPerSecond`, in time codes per second
// (include/umbra/coordinator/image/product_file.h). The movie shows one picture
// per file. Its rate is therefore framesPerSecond over the time codes between
// two files:
//
//   movie rate = framesPerSecond / spacing
//
// For example, frames rendered with --step=2 from a stage of 24 time codes
// per second play at 12 pictures per second. The movie then lasts as long
// as the animation. The files must be evenly spaced. A gap is a missing
// frame, not a pause.
//
// A picture is the display window of its file, the image as framed. The
// data window holds the rendered pixels, and may cover less than the display
// window. The rest of the picture is black. Each picture goes from ACEScg
// through OpenColorIO's display kDisplay and its view kView. Together they
// tone-map the picture to at most 1000 cd/m² in P3-D65. They then encode it
// with PQ in BT.2020's primaries.
//
// Why two passes. The movie's static metadata belongs in its header, which
// is written before the first picture. MaxCLL and MaxFALL are known only
// once every picture is seen. So Encode reads the frames twice:
// 1. The first pass measures the light levels.
// 2. The second pass converts and encodes the pictures.
// The second pass converts each picture again rather than keeping it. A long
// movie then needs the memory of one picture, not of all of them.
//
// The encoder runs at the constant quality kQuality, with the search effort
// kSpeed, on every hardware thread. These values are fixed for every movie,
// and no option changes them. At them, coding artifacts do not show on
// renders.

#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/bridge/ffmpeg/movie.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/rational.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::movie {

// The OpenColorIO display a movie is encoded for. It has BT.2020 primaries
// and the PQ transfer, which make HDR10's signal.
inline constexpr std::string_view kDisplay = "Rec.2100-PQ - Display";

// The view of kDisplay a movie is rendered through. It is ACES 2.0's output
// transform for a display of 1000 cd/m², with a P3 gamut and a D65 white.
inline constexpr std::string_view kView = "ACES 2.0 - HDR 1000 nits (P3 D65)";

// libaom's cq-level. At this level, a render's noise and gradients code
// without visible blocks or banding. The movie is a fraction of the frames'
// size.
inline constexpr base::bridge::ffmpeg::Quality kQuality{20};

// libaom's cpu-used. This search encodes several times faster than the
// slowest one. The file is a few percent larger at the same quality.
inline constexpr base::bridge::ffmpeg::Speed kSpeed{6};

// A sequence of frames, checked and ready to encode.
struct Sequence {
  // The files, in the order of their frames.
  std::vector<std::string> files;
  // The layer that every file has and the movie shows.
  std::string layer;
  // The display window that every file shares, which is the movie's
  // picture. `origin` is its top left pixel. `size` is its width and
  // height, both even.
  std::array<std::int32_t, 2> origin{};
  std::array<std::int32_t, 2> size{};
  // The width of a pixel over its height, as displayed.
  base::quantity::Rational sample_aspect_ratio;
  // The movie's pictures per second.
  base::quantity::Rational frame_rate;
};

// Reads the sequence of `files`, the frames of one render product, given in
// any order. ReadSequence reads only their headers. Before anything is
// encoded, it checks that:
// - each file has `frame` and `framesPerSecond`;
// - the files share the rate, the display window and the pixel aspect ratio;
// - the display window's width and height are even;
// - the frames are distinct and evenly spaced;
// - each file has the layer `layer`.
// Fails with kInvalidArgument when a check fails. The message names the file
// and what is wrong, or lists the frames missing between the first and the
// last. Fails with kNotFound when a file does not exist, and with
// kUnavailable when a file cannot be read.
[[nodiscard]] std::expected<Sequence, base::core::Error> ReadSequence(
    std::span<const std::string> files, std::string_view layer);

// What Encode wrote.
struct Encoded {
  // The movie's file.
  base::bridge::ffmpeg::MovieWritten written;
  // The movie's measured light levels.
  base::bridge::ffmpeg::ContentLightLevel light_level;
  // The time both passes took.
  std::chrono::duration<double> time{};
};

// Encodes `sequence` into the MP4 movie `file`, in two passes. The progress
// shows them as the phases "Measuring <file>" and "Encoding <file>"
// (include/umbra/base/diagnostic/progress.h). Encode writes the movie under its
// name with .tmp appended. Once the movie is complete, Encode renames it over
// `file`, so a failure leaves nothing behind. Fails with kNotFound when the
// OpenColorIO config lacks kDisplay or kView, or when a frame no longer
// exists. Fails with kUnavailable when a frame cannot be read or the movie
// cannot be written.
[[nodiscard]] std::expected<Encoded, base::core::Error> Encode(
    const Sequence& sequence, std::string_view file);

}  // namespace umbra::movie

UMBRA_ASSUME_NONNULL_END
