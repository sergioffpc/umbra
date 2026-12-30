// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the images of a render become a movie. This file owns what a movie is,
// what it is to encode one, and tone mapping.
//
// The problem. umbra renders an animation as many images, one OpenEXR file for
// each frame. The files are made for programs that work on images. A person who
// wants to watch the animation cannot play them: each file is large, holds
// light that no screen can show, and is on its own.
//
// The solution. A movie is one file that any player opens. `umbra encode` makes
// it from the frames, without rendering anything again
// (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md). It takes two
// steps, and each has a function here:
// 1. ReadSequence checks that the files are the frames of one animation, and
//    finds how fast to play them.
// 2. Encode turns the light of each frame into what a screen shows, and
//    compresses the pictures into the movie.
//
// The movie is an MP4 file, compressed with AV1, in HDR10, a format for screens
// that show very bright and very dark light together.
// include/umbra/base/bridge/ffmpeg/movie.h explains the three. The numbers that
// a picture is stored as are in include/umbra/movie/hdr10.h.
//
// A sequence. A sequence is the frames of one render product, an image that the
// scene asks for. It has one file per frame. Each file says two things about
// time (include/umbra/coordinator/image/product_file.h):
// - `frame` is its time code: its position on the timeline of the scene
//   (include/umbra/base/quantity/time_code.h);
// - `framesPerSecond` is how many time codes pass in one second. It counts time
//   codes and not files, whatever its name says.
//
// How fast a movie plays. The movie shows one picture per file. A render may
// skip time codes. With --step=2, umbra renders every second one:
//
//   time code   1   2   3   4   5   6   7
//             ──┼───┼───┼───┼───┼───┼───┼──▶
//   files       ■       ■       ■       ■
//               └───────┘
//            the spacing: 2 time codes
//
// Say that 24 time codes pass in one second. The files are 2 time codes apart,
// so 12 of them cover that second. The movie shows 12 pictures per second, and
// lasts as long as the animation:
//
//   pictures per second = framesPerSecond / spacing
//
// The rate is an exact fraction, not a decimal
// (include/umbra/base/quantity/rational.h).
//
// Missing frames. A render may have lost a file. The movie would then jump at
// that place, so ReadSequence refuses the files, and lists the frames that are
// missing. To find them, it takes the least distance between two files as the
// spacing. The files 1, 2, 5 and 7 have a spacing of 1, and lack 3, 4 and 6.
// ReadSequence knows only the files it gets. It cannot tell that a frame is
// missing before the first or after the last. Nor can it tell that every second
// one is missing: the files 1, 3 and 5 are a good sequence with a spacing of 2.
//
// The picture. An OpenEXR file has two rectangles
// (include/umbra/contract/product/image.h). The display window is the whole
// image, and becomes the picture of the movie. The data window is the part that
// was rendered. Where it does not reach, the picture is black. What it holds
// outside the display window is left out:
//
//   ┌───────────────┐  display window: the picture
//   │ black         │
//   │      ┌────────┼──┐
//   │      │ shown  │  │  data window: the rendered pixels
//   └──────┼────────┘  │
//          └───────────┘
//
// Tone mapping. A pixel of a frame holds the light of the scene, and that light
// has no upper limit. A white wall may hold 1, a lamp 100, and the sun far
// more. A screen has a brightest light that it can give. If every light above
// it were cut to it, the lamp, the sun and a bright cloud would all be the same
// white patch, with nothing to see inside.
//
// Tone mapping squeezes the light of the scene into what the screen can give.
// It does so with a curve. The brighter the light, the harder the curve
// squeezes it. A brighter light still comes out brighter, until the curve
// reaches the limit of the screen. This is what umbra's curve, from
// OpenColorIO's built-in config, makes of a gray pixel, whose red, green and
// blue are the same number. A cd/m² is the unit of how bright a surface looks:
//
//   light in the scene          0.18     1    10   100   1000
//   light on the screen, cd/m²    15   107   593   948   1000
//
// From 1 to 10, the light in the scene grows 10 times, and the light on the
// screen 5.5 times. From 10 to 100, it grows 10 times again, and the light on
// the screen only 1.6 times.
//
// The curve comes from OpenColorIO, a library that converts colors. It names a
// kind of screen a display, and a way to fit the light of a scene to it a view
// (include/umbra/base/bridge/ocio/ocio.h). umbra's movies use the display
// kDisplay and the view kView. The view starts from ACEScg, the red, green and
// blue of umbra's images (include/umbra/base/colorimetry/colorimetry.h). It
// does three things:
// 1. It tone-maps the light to at most 1000 cd/m².
// 2. It brings each color into P3-D65, the range of colors of a cinema screen,
//    with the white of daylight.
// 3. It encodes the result for the screen, in the red, green and blue of
//    BT.2020 and with the curve PQ.
//
// Why two passes. The movie tells the player how bright it gets, in two
// numbers, MaxCLL and MaxFALL (include/umbra/movie/hdr10.h). They are known
// only once every picture is converted. Yet they are part of what the movie is
// opened with, before its first picture. So Encode goes over the frames twice:
//
//   pass 1   frames ──▶ convert ──▶ measure ──▶ MaxCLL, MaxFALL
//                                                      │
//                                                      ▼
//   pass 2   frames ──▶ convert ──▶ compress ───▶ the movie
//
// The second pass reads and converts each frame again. Encode could keep the
// converted pictures of the first pass, but one of 1920 × 1080 pixels takes
// 25 MB, and a thousand of them 25 GB. Reading twice, Encode holds one at a
// time.
//
// The settings of the encoder. The encoder has a quality, kQuality, and a
// speed, kSpeed. They are the same for every movie, and no option changes them.
// The quality is chosen so that the compression does not show on a render. The
// encoder uses every hardware thread.

#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "umbra/base/bridge/ffmpeg/movie.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/rational.h"
#include "umbra/base/quantity/time_code.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::movie {

// The OpenColorIO display that movies are made for: a screen that takes the
// red, green and blue of BT.2020, encoded with PQ. Those are HDR10's.
inline constexpr std::string_view kDisplay = "Rec.2100-PQ - Display";

// The view of kDisplay that tone-maps the frames. It is the one that ACES 2.0,
// the film industry's color system, has for a screen that reaches 1000 cd/m²
// (nits are cd/m²), with the colors of P3 and the white D65.
inline constexpr std::string_view kView = "ACES 2.0 - HDR 1000 nits (P3 D65)";

// How much the encoder may round, as libaom's cq-level: 0 is the finest, and 63
// the coarsest (include/umbra/base/bridge/ffmpeg/movie.h). At 20, the noise and
// the smooth shades of a render show no blocks and no bands. The movie is still
// much smaller than its frames.
inline constexpr base::bridge::ffmpeg::Quality kQuality{20};

// How fast the encoder works, as libaom's cpu-used: 0 is the slowest, and 8 the
// fastest. At 6, it encodes several times faster than at 0. The file is a few
// percent larger at the same quality.
inline constexpr base::bridge::ffmpeg::Speed kSpeed{6};

// A sequence of frames, checked and ready to encode. ReadSequence makes it.
struct Sequence {
  // The files, in the order of their frames.
  std::vector<std::string> files;
  // The layer that every file has and the movie shows. It has the channels R, G
  // and B.
  std::string layer;
  // The display window that every file shares, which is the movie's picture, in
  // pixels. `origin` is its top left pixel: its column, then its row. `size` is
  // its width, then its height, both even.
  std::array<std::int32_t, 2> origin{};
  std::array<std::int32_t, 2> size{};
  // The width of a pixel over its height, as displayed. It is 1/1 for square
  // pixels. The movie passes it on to the player, which stretches the picture.
  base::quantity::Rational sample_aspect_ratio;
  // The movie's pictures per second.
  base::quantity::Rational frame_rate;
  // The time codes of the first and the last frame.
  base::quantity::TimeCode first;
  base::quantity::TimeCode last;
};

// Reads the sequence of `files`, the frames of one render product, given in
// any order. The movie is to show their layer `layer`. ReadSequence reads only
// the headers of the files, so it is fast, and finds what is wrong before
// anything is encoded. It checks that:
// - there is at least one file;
// - each file has `frame` and `framesPerSecond`;
// - the files share the rate, the display window and the pixel aspect ratio;
// - the display window's width and height are even;
// - each file has the layer, with the channels R, G and B, which a layer of
//   depths lacks;
// - the frames are distinct and evenly spaced, with none missing;
// - the movie's rate and pixel aspect ratio are fractions that a movie holds.
// A single file has no neighbor, and counts as 1 time code from the next.
//
// Fails with kInvalidArgument when a check fails. The message names the file
// and what is wrong, or lists the missing frames. Fails with kNotFound when a
// file does not exist, and with kUnavailable when a file cannot be read.
[[nodiscard]] std::expected<Sequence, base::core::Error> ReadSequence(
    std::span<const std::string> files, std::string_view layer);

// What Encode wrote.
struct Encoded {
  // The size of the movie's file, and the number of its pictures.
  base::bridge::ffmpeg::MovieWritten written;
  // MaxCLL and MaxFALL, as the first pass measured them.
  base::bridge::ffmpeg::ContentLightLevel light_level;
  // The time that the two passes took together.
  std::chrono::duration<double> time{};
};

// An encode that a stop request ended before its movie was complete.
struct Stopped {};

// How Encode ends, when it does not fail: with the movie that it wrote, or
// stopped.
using EncodeEnd = std::variant<Encoded, Stopped>;

// Encodes `sequence` into the MP4 movie `file`, in two passes. The progress
// shows them as the phases "Measuring <file>" and "Encoding <file>"
// (include/umbra/base/diagnostic/progress.h).
//
// Encode writes the movie under its name with .tmp appended. Once the movie is
// complete, Encode renames it to `file`, in place of any file there. So `file`
// is never half a movie, and a movie that `file` names stays until the new one
// is complete. When Encode fails, it removes the temporary file.
//
// Encode looks at `stop` before each frame of either pass. Once a stop is
// requested, it reads no more frames, removes the temporary file, leaves any
// file that `file` names as it is, and ends as Stopped.
//
// Fails with:
// - kNotFound when the OpenColorIO config lacks kDisplay or kView, or when a
//   frame no longer exists;
// - kInvalidArgument when the layer lacks one of the channels R, G and B, or
//   when OpenColorIO cannot convert the frames;
// - kUnavailable when a frame cannot be read or the movie cannot be written.
[[nodiscard]] std::expected<EncodeEnd, base::core::Error> Encode(
    const Sequence& sequence, std::string_view file,
    const std::stop_token& stop = {});

}  // namespace umbra::movie

UMBRA_ASSUME_NONNULL_END
