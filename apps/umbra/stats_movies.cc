// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra stats` lays out the figures of the movies. See
// apps/umbra/stats_movies.h.

#include "stats_movies.h"

#include <format>
#include <span>
#include <string>
#include <variant>

#include "stats_fields.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/movie/encode_stats.h"

namespace umbra::stats {
namespace {

using ::umbra::base::bridge::json::Object;
using ::umbra::base::bridge::json::Value;

// How many frames of `movie` were not finished: "all finished", or
// "2 not finished".
std::string UnfinishedText(const movie::EncodedMovie& movie) {
  if (movie.unfinished == base::quantity::FrameCount()) {
    return "all finished";
  }
  return std::format("{} not finished", movie.unfinished.Value());
}

// The line of `movie`, after its name: "color, 24 frames from 1 to 24, all
// finished, 118 MiB, 42.50 s".
std::string MovieLine(const movie::EncodedMovie& movie) {
  return Joined({
      movie.layer,
      std::format("{} from {} to {}",
                  Counted(movie.frames.Value(), "frame", "frames"),
                  movie.first_frame, movie.last_frame),
      UnfinishedText(movie),
      BytesPart(movie.bytes),
      Duration(movie.time),
  });
}

}  // namespace

std::string MoviesText(std::span<const movie::EncodedMovie> movies) {
  if (movies.empty()) {
    return {};
  }
  Lines lines(MarkStyle::kNone);
  lines.Add(0, "Movies");
  for (const movie::EncodedMovie& movie : movies) {
    lines.Add(1, movie.name, MovieLine(movie));
  }
  return lines.Take();
}

Value WithMovies(const Value& joined,
                 std::span<const movie::EncodedMovie> movies) {
  const auto* const members = std::get_if<Object>(&joined.data());
  Object object = members == nullptr ? Object() : *members;
  object.push_back({.name = "encode", .value = movie::MoviesObject(movies)});
  return object;
}

}  // namespace umbra::stats
