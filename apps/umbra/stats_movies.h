// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What `umbra stats` shows of the movies of a scene's runs: the figures that
// `umbra encode` wrote into `stats.encode.json`
// (include/umbra/movie/encode_stats.h).
//
// The problem. The stats files of the frames say how the render went
// (apps/umbra/stats_view.h). The movies of the frames are made later, by
// another command, and their figures lie in a file of their own in the
// settings' directory. The user asks about the scene, and wants both.
//
// The solution. A section of the movies follows the frames, one line per
// movie: its name, the layer that it shows, its frames and how many of them
// were not finished, the size of its file and the time that its encode took:
//
//   Movies
//     shot010-beauty.mp4: color, 24 frames from 1 to 24, all finished,
//       118 MiB, 42.50 s
//
// (on one line). With --json, the movies are the member `encode` of the
// joined object, beside `frames` and `totals`. A movie is made of many frames,
// so with --frame neither shows, and --node and --compare leave them out too.
// A settings' directory without the file has no section, and that is no
// error.

#pragma once

#include <span>
#include <string>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"
#include "umbra/movie/encode_stats.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::stats {

// The section of `movies`, ending with a newline: a heading, then one line per
// movie, in their order. Empty when there is no movie.
[[nodiscard]] std::string MoviesText(
    std::span<const movie::EncodedMovie> movies);

// `joined`, the object of JoinedReport (apps/umbra/stats_view.h), with the
// member `encode` after its own: the entries of `movies`, each under its name,
// as the file holds them.
[[nodiscard]] base::bridge::json::Value WithMovies(
    const base::bridge::json::Value& joined,
    std::span<const movie::EncodedMovie> movies);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
