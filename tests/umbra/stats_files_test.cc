// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks how `umbra stats` finds and reads a run's stats files
// (apps/umbra/stats_files.h). The tests check that:
// - a run directory's files are read in the order of their frames;
// - the temporary file of a write in progress is left out;
// - one stats file is read on its own;
// - a path with no stats file, a file that is not JSON, and a file of
//   another schema are refused, naming the file;
// - a frame is found by its name, and a missing one names those there are.
//
// Each test writes its files into a directory of its own, under the
// system's temporary directory, and removes it at its end.

#include "stats_files.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

#include "umbra/base/core/error.h"

namespace umbra::umbra {
namespace {

using ::umbra::base::core::ErrorCode;
using ::umbra::stats::FindFrame;
using ::umbra::stats::FrameName;
using ::umbra::stats::ReadStats;
using ::umbra::stats::StatsPathOf;

// A run directory of the test's own, removed at the test's end.
class StatsFilesTest : public testing::Test {
 protected:
  void SetUp() override {
    const auto* const test =
        testing::UnitTest::GetInstance()->current_test_info();
    directory_ =
        std::filesystem::temp_directory_path() /
        std::format("umbra_stats_files_test_{}_{}", getpid(), test->name());
    std::filesystem::remove_all(directory_);
    std::filesystem::create_directories(directory_);
  }

  void TearDown() override {
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
  }

  // Writes `text` into the file `name` of the run directory.
  void Write(std::string_view name, std::string_view text) const {
    std::ofstream(directory_ / name) << text;
  }

  // The report of the frame `frame`, a JSON number or null, of schema
  // `schema`.
  static std::string Report(std::string_view frame, int schema = 1) {
    return std::format(R"({{"schema":{},"frame":{},"seconds":1.0}})", schema,
                       frame);
  }

  // The run directory.
  std::filesystem::path directory_;
};

TEST_F(StatsFilesTest, ReadsTheFilesInTheOrderOfTheirFrames) {
  Write("stats.0012.json", Report("12"));
  Write("stats.0002.5.json", Report("2.5"));
  Write("stats.0010.json", Report("10"));
  Write("stats.0011.json.tmp", R"({"schema":1,"fr)");
  Write("beauty.0010.exr", "");
  const auto frames = ReadStats(directory_);
  ASSERT_TRUE(frames.has_value()) << frames.error().message();
  ASSERT_EQ(frames->size(), 3U);
  EXPECT_EQ(FrameName(frames->at(0).report), "2.5");
  EXPECT_EQ(FrameName(frames->at(1).report), "10");
  EXPECT_EQ(FrameName(frames->at(2).report), "12");
  EXPECT_EQ(StatsPathOf(directory_), directory_);
}

TEST_F(StatsFilesTest, ReadsOneFileOnItsOwn) {
  Write("stats.json", Report("null"));
  const auto frames = ReadStats(directory_ / "stats.json");
  ASSERT_TRUE(frames.has_value()) << frames.error().message();
  ASSERT_EQ(frames->size(), 1U);
  EXPECT_EQ(FrameName(frames->front().report), "default");
  EXPECT_EQ(StatsPathOf(directory_), directory_ / "stats.json");
}

TEST_F(StatsFilesTest, RefusesADirectoryWithNoStatsFile) {
  Write("stats.json.tmp", Report("null"));
  const auto frames = ReadStats(directory_);
  ASSERT_FALSE(frames.has_value());
  EXPECT_EQ(frames.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_NE(frames.error().message().find("holds no stats file"),
            std::string::npos)
      << frames.error().message();
  EXPECT_FALSE(StatsPathOf(directory_).has_value());
  EXPECT_FALSE(StatsPathOf(directory_ / "missing").has_value());
}

TEST_F(StatsFilesTest, RefusesAPathThatDoesNotExist) {
  const auto frames = ReadStats(directory_ / "missing");
  ASSERT_FALSE(frames.has_value());
  EXPECT_EQ(frames.error().code(), ErrorCode::kInvalidArgument);
}

TEST_F(StatsFilesTest, RefusesAFileThatIsNotJson) {
  Write("stats.json", R"({"schema":1,)");
  const auto frames = ReadStats(directory_);
  ASSERT_FALSE(frames.has_value());
  EXPECT_EQ(frames.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_NE(frames.error().message().find("stats.json' is not JSON"),
            std::string::npos)
      << frames.error().message();
}

TEST_F(StatsFilesTest, RefusesAFileOfAnotherSchema) {
  Write("stats.json", Report("null", 4));
  const auto frames = ReadStats(directory_);
  ASSERT_FALSE(frames.has_value());
  EXPECT_EQ(frames.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_NE(frames.error().message().find(
                "is of schema 4; this umbra reads schema 1"),
            std::string::npos)
      << frames.error().message();
}

TEST_F(StatsFilesTest, FindsAFrameByItsName) {
  Write("stats.0001.json", Report("1"));
  Write("stats.0002.json", Report("2"));
  const auto frames = ReadStats(directory_);
  ASSERT_TRUE(frames.has_value()) << frames.error().message();
  const auto found = FindFrame(*frames, "2");
  ASSERT_TRUE(found.has_value()) << found.error().message();
  EXPECT_EQ(frames->at(*found).path.filename(), "stats.0002.json");
  const auto missing = FindFrame(*frames, "3");
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().message(),
            "stats: the run has no frame 3; it has 1, 2");
}

}  // namespace
}  // namespace umbra::umbra
