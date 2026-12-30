// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The file of figures that `umbra encode` writes of its movies,
// `stats.encode.json`. This file owns what the file holds, and how it is
// written and read.
//
// The problem. `umbra encode` ends each movie with one line on stderr: its
// frames, its rate, its size and its time. The log scrolls away, and a script
// cannot read it. The figures of a render's frames stay in their stats files
// (apps/umbra/stats_report.h), and those of its movies have to stay too.
//
// The solution. `umbra encode` writes one JSON object into the settings'
// directory, beside the movies:
//
//   output/shot010/final/          the settings' directory
//   ├── 1-24/                      a run directory, with frames
//   ├── shot010-beauty.mp4         a movie
//   └── stats.encode.json          the figures of the movies
//
// `umbra stats` shows it after the frames, and so can any script read it.
// apps/umbra/diagnostics.md describes every field for the people who read
// them.
//
// What the file holds. The schema's version comes first, as in every file of
// figures that umbra writes. Then comes one entry per movie, under its name. A
// movie in a subdirectory of the settings' directory, such as
// `color/shot010-beauty.mp4`, is named by its path from there. An entry holds:
// - the product, as messages name it, and the layer that the movie shows;
// - the frames: how many, the time codes of the first and the last, and how
//   many were not finished;
// - the movie's pictures per second, as a fraction, and the size of its
//   picture;
// - the size of its file, and MaxCLL and MaxFALL
//   (include/umbra/movie/hdr10.h);
// - the time that its two passes took together, in seconds;
// - the date and the time of the encode, in UTC, as ISO 8601 writes them:
//   "2026-12-27T15:42:10Z".
//
//   {"schema":1,"movies":{"shot010-beauty.mp4":{"product":"/Render/beauty",
//    "layer":"color","frames":24,"first_frame":1,"last_frame":24, ...}}}
//
// The file is whole. Each `umbra encode` writes the whole file, with the movies
// that it wrote, and nothing of the file before it. So the file always says
// what the last command did. Of two commands at once, the file of the last to
// end stays.
//
// Half a file. The text goes first into a temporary file beside it, whose name
// holds the number of the process: `stats.encode.json.4242.tmp`. Then the
// temporary file is renamed to `stats.encode.json`, and the kernel replaces the
// name in one step (rename(2)). Whoever opens the file finds all of it or
// none. Two commands at once write two temporary files, so neither writes into
// the other's.
//
// The schema. Its version is 1 while umbra's own version is 0.X.Y, even when a
// field changes (CONTRIBUTING.md, "Formats that outlive a build").

#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/bridge/ffmpeg/movie.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/rational.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/movie/encode.h"
#include "umbra/movie/movie_plan.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::movie {

// The name of the file, in the settings' directory.
inline constexpr std::string_view kEncodeStatsFile = "stats.encode.json";

// The version of the schema that the file follows. ReadEncodeStats refuses a
// file of any other.
inline constexpr int kEncodeStatsSchema = 1;

// The figures of one movie that `umbra encode` wrote.
struct EncodedMovie {
  // The movie's path from the settings' directory: "shot010-beauty.mp4", or
  // "color/shot010-beauty.mp4". It keys the movie's entry.
  std::string name;
  // The product, as messages name it: its prim's path, or "the implicit
  // product".
  std::string product;
  // The layer of the frames that the movie shows.
  std::string layer;
  // How many frames the movie shows.
  base::quantity::FrameCount frames;
  // The time codes of its first and its last frame.
  base::quantity::TimeCode first_frame;
  base::quantity::TimeCode last_frame;
  // How many of its frames were not finished.
  base::quantity::FrameCount unfinished;
  // Its pictures per second.
  base::quantity::Rational frame_rate;
  // The width and the height of its picture, in pixels.
  std::array<std::int32_t, 2> size{};
  // The size of its file.
  base::quantity::Bytes bytes;
  // MaxCLL and MaxFALL.
  base::bridge::ffmpeg::ContentLightLevel light_level;
  // The time that the two passes took together.
  std::chrono::duration<double> time{};
  // The date and the time of the encode, as EncodeTime writes them.
  std::string encoded_at;
};

// `when` as the file holds the date and the time of an encode: in UTC, to the
// second, as ISO 8601 writes them, such as "2026-12-27T15:42:10Z".
[[nodiscard]] std::string EncodeTime(
    std::chrono::system_clock::time_point when);

// The figures of `movie`, whose frames are `sequence`, and which Encode wrote
// as `encoded` at `when`. `settings` is the settings' directory, which the
// movie's name starts from.
[[nodiscard]] EncodedMovie EncodedMovieOf(
    const PlannedMovie& movie, const Sequence& sequence, const Encoded& encoded,
    const std::filesystem::path& settings,
    std::chrono::system_clock::time_point when);

// The entries of `movies` as one JSON object, each under its name, in the
// order of `movies`. It is the `movies` member of the file.
[[nodiscard]] base::bridge::json::Value MoviesObject(
    std::span<const EncodedMovie> movies);

// Writes the file of `movies` into the settings' directory `settings`, in
// place of any file there. The directory must exist. Fails with kUnavailable,
// naming the file and the cause, when the file cannot be written. Fails with
// the serializer's error code when the text cannot be built. On failure, no
// temporary file is left.
[[nodiscard]] std::expected<void, base::core::Error> WriteEncodeStats(
    const std::filesystem::path& settings,
    std::span<const EncodedMovie> movies);

// Reads the file of the settings' directory `settings`. None when there is no
// file. Fails with kInvalidArgument, naming the file, when it is not JSON, its
// schema is not kEncodeStatsSchema, or an entry lacks a field or holds one of
// another kind. Fails with kUnavailable when the file cannot be read.
[[nodiscard]] std::expected<std::optional<std::vector<EncodedMovie>>,
                            base::core::Error>
ReadEncodeStats(const std::filesystem::path& settings);

}  // namespace umbra::movie

UMBRA_ASSUME_NONNULL_END
