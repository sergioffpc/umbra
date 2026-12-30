// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks what `umbra stats` shows of the movies of a scene's runs
// (apps/umbra/stats_movies.h). The tests check that:
// - the section has a heading and one line per movie, in their order, with the
//   layer, the frames, how many were not finished, the size and the time;
// - there is no section without a movie;
// - the joined JSON keeps its members, and gains `encode`, with each movie
//   under its name.

#include "stats_movies.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/rational.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/movie/encode_stats.h"

namespace umbra::umbra {
namespace {

using ::umbra::base::bridge::json::Find;
using ::umbra::base::bridge::json::Object;
using ::umbra::base::bridge::json::Value;
using ::umbra::base::quantity::Bytes;
using ::umbra::base::quantity::FrameCount;
using ::umbra::base::quantity::Rational;
using ::umbra::base::quantity::TimeCode;
using ::umbra::movie::EncodedMovie;
using ::umbra::stats::MoviesText;
using ::umbra::stats::WithMovies;

// The figures of the movie `name`, of frames 1 to 24 in 42.5 s, of which
// `unfinished` were not finished.
EncodedMovie MovieNamed(std::string name, std::uint32_t unfinished) {
  return {
      .name = std::move(name),
      .product = "/Render/beauty",
      .layer = "color",
      .frames = FrameCount(24),
      .first_frame = TimeCode(1.0),
      .last_frame = TimeCode(24.0),
      .unfinished = FrameCount(unfinished),
      .frame_rate = Rational(24, 1),
      .size = {1920, 1080},
      .bytes = Bytes(3 * 1024 * 1024),
      .light_level = {},
      .time = std::chrono::duration<double>(42.5),
      .encoded_at = "2026-12-27T15:42:10Z",
  };
}

// Each movie has a line under the heading, in the order of the file.
TEST(StatsMoviesTest, ShowsOneLinePerMovie) {
  const std::vector<EncodedMovie> movies = {
      MovieNamed("shot010-beauty.mp4", 0),
      MovieNamed("color/shot010-albedo.mp4", 2),
  };

  EXPECT_EQ(MoviesText(movies),
            "Movies\n"
            "  shot010-beauty.mp4: color, 24 frames from 1 to 24, all "
            "finished, 3 MiB, 42.50 s\n"
            "  color/shot010-albedo.mp4: color, 24 frames from 1 to 24, 2 not "
            "finished, 3 MiB, 42.50 s\n");
}

// A file without a movie shows no section.
TEST(StatsMoviesTest, ShowsNothingWithoutAMovie) {
  EXPECT_EQ(MoviesText({}), "");
}

// `encode` follows the members of the joined object, and holds each movie
// under its name.
TEST(StatsMoviesTest, AddsTheMoviesAsEncode) {
  const Value joined = Object{
      {.name = "frames", .value = base::bridge::json::Array()},
      {.name = "totals", .value = Object()},
  };
  const std::vector<EncodedMovie> movies = {MovieNamed("a-beauty.mp4", 0)};

  const Value report = WithMovies(joined, movies);

  const auto* const members = std::get_if<Object>(&report.data());
  ASSERT_NE(members, nullptr);
  ASSERT_EQ(members->size(), 3U);
  EXPECT_EQ(members->at(0).name, "frames");
  EXPECT_EQ(members->at(1).name, "totals");
  EXPECT_EQ(members->at(2).name, "encode");
  const Value* const movie = Find(members->at(2).value, "a-beauty.mp4");
  ASSERT_NE(movie, nullptr);
  const Value* const layer = Find(*movie, "layer");
  ASSERT_NE(layer, nullptr);
  EXPECT_EQ(std::get<std::string>(layer->data()), "color");
}

}  // namespace
}  // namespace umbra::umbra
