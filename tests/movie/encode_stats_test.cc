// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the file of figures that `umbra encode` writes,
// include/umbra/movie/encode_stats.h. The module is right when:
// - the date and the time of an encode are kept to the second, and the file
//   holds them in UTC, as ISO 8601 writes them;
// - a movie's figures come from its plan, its sequence and what Encode wrote,
//   and a movie in a subdirectory is named by its path from the settings'
//   directory;
// - what WriteEncodeStats writes, ReadEncodeStats reads back, every field and
//   the order of the movies included, and a fractional frame stays one;
// - each write replaces the whole file, and leaves no temporary file;
// - a settings' directory without the file has no figures, and no error;
// - a file of another schema, a file that is not JSON, an entry that lacks a
//   field, and a time written otherwise are refused, naming the file, and the
//   movie and the field of an entry;
// - a file that cannot be written fails with kUnavailable.

#include "umbra/movie/encode_stats.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/bridge/ffmpeg/movie.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/rational.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/movie/encode.h"
#include "umbra/movie/movie_plan.h"

namespace umbra::movie {
namespace {

using ::umbra::base::core::ErrorCode;
using ::umbra::base::quantity::Bytes;
using ::umbra::base::quantity::FrameCount;
using ::umbra::base::quantity::Rational;
using ::umbra::base::quantity::TimeCode;
using Nits = ::umbra::base::quantity::Nits<std::uint16_t>;

// A directory of the test's own under GoogleTest's temporary directory,
// empty. Its name holds the number of the process, so two runs of the tests at
// once never share it.
std::filesystem::path EmptyDirectory(std::string_view name) {
  const std::filesystem::path directory =
      std::filesystem::path(::testing::TempDir()) /
      std::format("{}_{}", name, ::getpid());
  std::filesystem::remove_all(directory);
  std::filesystem::create_directories(directory);
  return directory;
}

// 27 December 2026 at 15:42:10 UTC, and `extra` after it.
std::chrono::system_clock::time_point EncodedAt(
    std::chrono::milliseconds extra = std::chrono::milliseconds(0)) {
  return std::chrono::sys_days(std::chrono::year(2026) / 12 / 27) +
         std::chrono::hours(15) + std::chrono::minutes(42) +
         std::chrono::seconds(10) + extra;
}

// The figures of a movie named `name`, of frames 1 to 24 at 24000/1001.
EncodedMovie MovieNamed(std::string name) {
  return {
      .name = std::move(name),
      .product = "/Render/beauty",
      .layer = "color",
      .frames = FrameCount(24),
      .first_frame = TimeCode(1.0),
      .last_frame = TimeCode(24.0),
      .unfinished = FrameCount(2),
      .frame_rate = Rational(24000, 1001),
      .size = {1920, 1080},
      .bytes = Bytes(123456789),
      .light_level =
          {
              .max_content_light_level = Nits(812),
              .max_frame_average_light_level = Nits(97),
          },
      .time = std::chrono::duration<double>(42.5),
      .encoded_at = std::chrono::floor<std::chrono::seconds>(EncodedAt()),
  };
}

// Writes `text` into the file of the settings' directory `settings`.
void WriteFile(const std::filesystem::path& settings, std::string_view text) {
  std::ofstream(settings / kEncodeStatsFile) << text;
}

// Checks that `read` holds every figure of `written`.
void ExpectSame(const EncodedMovie& read, const EncodedMovie& written) {
  EXPECT_EQ(read.name, written.name);
  EXPECT_EQ(read.product, written.product);
  EXPECT_EQ(read.layer, written.layer);
  EXPECT_EQ(read.frames, written.frames);
  EXPECT_EQ(read.first_frame, written.first_frame);
  EXPECT_EQ(read.last_frame, written.last_frame);
  EXPECT_EQ(read.unfinished, written.unfinished);
  EXPECT_EQ(read.frame_rate.Numerator(), written.frame_rate.Numerator());
  EXPECT_EQ(read.frame_rate.Denominator(), written.frame_rate.Denominator());
  EXPECT_EQ(read.size, written.size);
  EXPECT_EQ(read.bytes, written.bytes);
  EXPECT_EQ(read.light_level.max_content_light_level,
            written.light_level.max_content_light_level);
  EXPECT_EQ(read.light_level.max_frame_average_light_level,
            written.light_level.max_frame_average_light_level);
  EXPECT_EQ(read.time, written.time);
  EXPECT_EQ(read.encoded_at, written.encoded_at);
}

// The file holds the date and the time of an encode in UTC, as ISO 8601
// writes them, and they read back as the same time.
TEST(EncodeStatsTest, WritesTheTimeOfAnEncodeInUtc) {
  const std::filesystem::path settings = EmptyDirectory("encode_stats_time");

  ASSERT_TRUE(
      WriteEncodeStats(settings, std::vector{MovieNamed("a.mp4")}).has_value());
  std::ifstream file(settings / kEncodeStatsFile);
  const std::string text((std::istreambuf_iterator<char>(file)), {});
  const auto read = ReadEncodeStats(settings);

  EXPECT_TRUE(text.contains(R"("encoded_at":"2026-12-27T15:42:10Z")")) << text;
  ASSERT_TRUE(read.has_value()) << read.error().message();
  ASSERT_TRUE(read->has_value());
  EXPECT_EQ((*read)->front().encoded_at, EncodedAt());
}

// A movie's figures come from its plan, its sequence and what Encode wrote.
// The movie `color/shot010-beauty.mp4` of the settings' directory is named by
// that path.
TEST(EncodeStatsTest, TakesAMoviesFiguresFromItsPlanSequenceAndEncode) {
  const std::filesystem::path settings = "output/shot010/final";
  const PlannedMovie planned{
      .product = "/Render/beauty",
      .file = settings / "color" / "shot010-beauty.mp4",
      .frames = {},
      .directories = {},
      .layer = "color",
      .unfinished = FrameCount(1),
  };
  const Sequence sequence{
      .files = {"a.exr", "b.exr", "c.exr"},
      .layer = "denoised",
      .origin = {0, 0},
      .size = {640, 480},
      .sample_aspect_ratio = Rational(1, 1),
      .frame_rate = Rational(12, 1),
      .first = TimeCode(1.0),
      .last = TimeCode(5.0),
  };
  const Encoded encoded{
      .written = {.bytes = Bytes(4096), .pictures = 3},
      .light_level = {.max_content_light_level = Nits(500),
                      .max_frame_average_light_level = Nits(40)},
      .time = std::chrono::duration<double>(1.5),
  };

  const EncodedMovie movie =
      EncodedMovieOf(planned, sequence, encoded, settings,
                     EncodedAt(std::chrono::milliseconds(750)));

  EXPECT_EQ(movie.name, "color/shot010-beauty.mp4");
  EXPECT_EQ(movie.product, "/Render/beauty");
  EXPECT_EQ(movie.layer, "denoised");
  EXPECT_EQ(movie.frames, FrameCount(3));
  EXPECT_EQ(movie.first_frame, TimeCode(1.0));
  EXPECT_EQ(movie.last_frame, TimeCode(5.0));
  EXPECT_EQ(movie.unfinished, FrameCount(1));
  EXPECT_EQ(movie.frame_rate.Numerator(), 12);
  EXPECT_EQ(movie.size.at(0), 640);
  EXPECT_EQ(movie.size.at(1), 480);
  EXPECT_EQ(movie.bytes, Bytes(4096));
  EXPECT_EQ(movie.light_level.max_content_light_level, Nits(500));
  EXPECT_EQ(movie.time, std::chrono::duration<double>(1.5));
  EXPECT_EQ(movie.encoded_at, EncodedAt());
}

// The file of two movies reads back as the same two, in their order.
TEST(EncodeStatsTest, ReadsBackEveryFieldOfEveryMovie) {
  const std::filesystem::path settings = EmptyDirectory("encode_stats_both");
  std::vector<EncodedMovie> movies = {MovieNamed("shot010-beauty.mp4"),
                                      MovieNamed("color/shot010-albedo.mp4")};
  movies.at(1).product = "/Render/albedo";
  movies.at(1).first_frame = TimeCode(12.5);

  ASSERT_TRUE(WriteEncodeStats(settings, movies).has_value());
  const auto read = ReadEncodeStats(settings);

  ASSERT_TRUE(read.has_value()) << read.error().message();
  ASSERT_TRUE(read->has_value());
  ASSERT_EQ((*read)->size(), 2U);
  ExpectSame((*read)->at(0), movies.at(0));
  ExpectSame((*read)->at(1), movies.at(1));
}

// A second write of one movie leaves a file of that movie alone, and no
// temporary file beside it.
TEST(EncodeStatsTest, ReplacesTheWholeFile) {
  const std::filesystem::path settings = EmptyDirectory("encode_stats_whole");
  const std::vector<EncodedMovie> first = {MovieNamed("a-beauty.mp4"),
                                           MovieNamed("a-albedo.mp4")};
  const std::vector<EncodedMovie> second = {MovieNamed("a-albedo.mp4")};

  ASSERT_TRUE(WriteEncodeStats(settings, first).has_value());
  ASSERT_TRUE(WriteEncodeStats(settings, second).has_value());
  const auto read = ReadEncodeStats(settings);

  ASSERT_TRUE(read.has_value()) << read.error().message();
  ASSERT_TRUE(read->has_value());
  ASSERT_EQ((*read)->size(), 1U);
  EXPECT_EQ((*read)->front().name, "a-albedo.mp4");
  std::vector<std::filesystem::path> files;
  for (const auto& entry : std::filesystem::directory_iterator(settings)) {
    files.push_back(entry.path().filename());
  }
  EXPECT_EQ(files, std::vector<std::filesystem::path>{kEncodeStatsFile});
}

// A settings' directory without the file has no figures of movies, and that
// is no error.
TEST(EncodeStatsTest, ReadsNothingWithoutTheFile) {
  const auto read = ReadEncodeStats(EmptyDirectory("encode_stats_none"));

  ASSERT_TRUE(read.has_value()) << read.error().message();
  EXPECT_FALSE(read->has_value());
}

// A file of schema 2 is refused, naming the file.
TEST(EncodeStatsTest, RefusesAnotherSchema) {
  const std::filesystem::path settings = EmptyDirectory("encode_stats_schema");
  WriteFile(settings, R"({"schema":2,"movies":{}})");

  const auto read = ReadEncodeStats(settings);

  ASSERT_FALSE(read.has_value());
  EXPECT_EQ(read.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(read.error().message().contains(kEncodeStatsFile))
      << read.error().message();
  EXPECT_TRUE(read.error().message().contains("schema 1"))
      << read.error().message();
}

// A file that is not JSON is refused.
TEST(EncodeStatsTest, RefusesAFileThatIsNotJson) {
  const std::filesystem::path settings = EmptyDirectory("encode_stats_json");
  WriteFile(settings, "{\"schema\":1,");

  const auto read = ReadEncodeStats(settings);

  ASSERT_FALSE(read.has_value());
  EXPECT_EQ(read.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(read.error().message().contains("is not JSON"))
      << read.error().message();
}

// An entry without its layer is refused, naming the movie.
TEST(EncodeStatsTest, RefusesAnEntryThatLacksAField) {
  const std::filesystem::path settings = EmptyDirectory("encode_stats_field");
  WriteFile(settings,
            R"({"schema":1,"movies":{"a.mp4":{"product":"/Render/beauty"}}})");

  const auto read = ReadEncodeStats(settings);

  ASSERT_FALSE(read.has_value());
  EXPECT_EQ(read.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(read.error().message().contains("'a.mp4'"))
      << read.error().message();
  EXPECT_TRUE(read.error().message().contains("'layer'"))
      << read.error().message();
}

// A time that is not written as umbra writes it is refused, naming the field.
TEST(EncodeStatsTest, RefusesATimeWrittenOtherwise) {
  const std::filesystem::path settings = EmptyDirectory("encode_stats_when");
  ASSERT_TRUE(
      WriteEncodeStats(settings, std::vector{MovieNamed("a.mp4")}).has_value());
  std::ifstream file(settings / kEncodeStatsFile);
  std::string text((std::istreambuf_iterator<char>(file)), {});
  file.close();
  const std::size_t place = text.find("2026-12-27T15:42:10Z");
  ASSERT_NE(place, std::string::npos);
  text.replace(place, 20, "2026-02-30T15:42:10Z");
  WriteFile(settings, text);

  const auto read = ReadEncodeStats(settings);

  ASSERT_FALSE(read.has_value());
  EXPECT_EQ(read.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(read.error().message().contains("'encoded_at'"))
      << read.error().message();
}

// A settings' directory that does not exist takes no file.
TEST(EncodeStatsTest, FailsWhenTheFileCannotBeWritten) {
  const std::filesystem::path settings =
      EmptyDirectory("encode_stats_missing") / "gone";

  const auto written =
      WriteEncodeStats(settings, std::vector{MovieNamed("a.mp4")});

  ASSERT_FALSE(written.has_value());
  EXPECT_EQ(written.error().code(), ErrorCode::kUnavailable);
}

}  // namespace
}  // namespace umbra::movie
