// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks how `umbra stats` joins the stats files of a scene's runs
// (apps/umbra/stats_files.h). The tests check that:
// - the runs' files are joined in the order of their frames;
// - the temporary file of a write in progress is left out;
// - a frame that two runs hold is refused, naming the frame and both runs;
// - a run that has not completed joins with the frames it has written, and is
//   counted. It holds a checkpoint, or lacks a frame;
// - runs with no stats file are refused;
// - a file that is not JSON, or of another schema, is refused, naming the file;
// - a frame is found by its name, and a missing one names those there are.
//
// Each test writes its runs into a settings' directory of its own, under
// the system's temporary directory, and removes it at its end.

#include "stats_files.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/coordinator/directory/run_directory.h"

namespace umbra::umbra {
namespace {

using ::umbra::base::core::ErrorCode;
using ::umbra::base::quantity::FrameCount;
using ::umbra::coordinator::directory::RunProgress;
using ::umbra::stats::FindFrame;
using ::umbra::stats::FrameName;
using ::umbra::stats::HasStatsFile;
using ::umbra::stats::JoinRuns;
using ::umbra::stats::RunToJoin;

// A settings' directory of the test's own, removed at the test's end.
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

  // Writes `text` into the file `name` of the run directory `run`.
  void Write(std::string_view run, std::string_view name,
             std::string_view text) const {
    std::filesystem::create_directories(directory_ / run);
    std::ofstream(directory_ / run / name) << text;
  }

  // The run directory `run`, of `frames` frames, completed or not.
  [[nodiscard]] RunToJoin Run(
      std::string_view run, std::uint32_t frames,
      RunProgress progress = RunProgress::kCompleted) const {
    return {
        .directory = directory_ / run,
        .name = std::string(run),
        .frames = FrameCount(frames),
        .progress = progress,
    };
  }

  // The report of the frame `frame`, a JSON number or null, of schema
  // `schema`.
  static std::string Report(std::string_view frame, int schema = 1) {
    return std::format(R"({{"schema":{},"frame":{},"seconds":1.0}})", schema,
                       frame);
  }

  // The settings' directory.
  std::filesystem::path directory_;
};

// The frames come in the order of their time codes, whichever run they are
// from, and the default time first. A temporary file and an image beside them
// are left out.
TEST_F(StatsFilesTest, JoinsTheRunsInTheOrderOfTheirFrames) {
  Write("10-12", "stats.0012.json", Report("12"));
  Write("10-12", "stats.0010.json", Report("10"));
  Write("10-12", "stats.0011.json.tmp", R"({"schema":1,"fr)");
  Write("10-12", "beauty.0010.exr", "");
  Write("1-3", "stats.0002.5.json", Report("2.5"));
  Write("default", "stats.json", Report("null"));
  const std::vector<RunToJoin> runs = {Run("default", 1), Run("1-3", 1),
                                       Run("10-12", 2)};
  const auto joined = JoinRuns(runs);
  ASSERT_TRUE(joined.has_value()) << joined.error().message();
  ASSERT_EQ(joined->frames.size(), 4U);
  EXPECT_EQ(FrameName(joined->frames.at(0).report), "default");
  EXPECT_EQ(FrameName(joined->frames.at(1).report), "2.5");
  EXPECT_EQ(FrameName(joined->frames.at(2).report), "10");
  EXPECT_EQ(FrameName(joined->frames.at(3).report), "12");
  EXPECT_TRUE(joined->not_completed.empty());
  EXPECT_TRUE(HasStatsFile(directory_ / "10-12"));
}

// Runs of frames 1 to 2 and 2 to 3 both hold frame 2, and umbra does not
// choose. The error names the file and both directories, and says what to do.
TEST_F(StatsFilesTest, RefusesAFrameThatTwoRunsHold) {
  Write("1-2", "stats.0001.json", Report("1"));
  Write("1-2", "stats.0002.json", Report("2"));
  Write("2-3", "stats.0002.json", Report("2"));
  Write("2-3", "stats.0003.json", Report("3"));
  const std::vector<RunToJoin> runs = {Run("1-2", 2), Run("2-3", 2)};
  const auto joined = JoinRuns(runs);
  ASSERT_FALSE(joined.has_value());
  EXPECT_EQ(joined.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(joined.error().message().contains(std::format(
      "'stats.0002.json' in '{}' and '{}'", (directory_ / "1-2").string(),
      (directory_ / "2-3").string())))
      << joined.error().message();
  EXPECT_TRUE(joined.error().message().contains(
      "Delete the run directory whose frames do not belong"))
      << joined.error().message();
}

// A run that has not completed gives the frames it has written, and is counted.
// One of the two runs has written 1 frame of 4. The other has none yet, only
// its checkpoint.
TEST_F(StatsFilesTest, JoinsTheWrittenFramesOfARunNotCompleted) {
  Write("1-2", "stats.0001.json", Report("1"));
  Write("1-2", "stats.0002.json", Report("2"));
  Write("3-6", "stats.0003.json", Report("3"));
  Write("7-8", "checkpoint.0007", "");
  const std::vector<RunToJoin> runs = {
      Run("1-2", 2), Run("3-6", 4, RunProgress::kNotCompleted),
      Run("7-8", 2, RunProgress::kNotCompleted)};
  const auto joined = JoinRuns(runs);
  ASSERT_TRUE(joined.has_value()) << joined.error().message();
  EXPECT_EQ(joined->frames.size(), 3U);
  ASSERT_EQ(joined->not_completed.size(), 2U);
  EXPECT_EQ(joined->not_completed.at(0).name, "3-6");
  EXPECT_EQ(joined->not_completed.at(0).written, FrameCount(1));
  EXPECT_EQ(joined->not_completed.at(0).frames, FrameCount(4));
  EXPECT_EQ(joined->not_completed.at(1).name, "7-8");
  EXPECT_EQ(joined->not_completed.at(1).written, FrameCount(0));
}

// A run that was killed before its first checkpoint has none. It counts as not
// completed all the same, since it lacks frames. The run of the default time
// has one frame, and here it lacks that one.
TEST_F(StatsFilesTest, CountsARunThatLacksFramesWithoutACheckpoint) {
  for (int frame = 1; frame <= 20; ++frame) {
    Write("1-24", std::format("stats.{:04}.json", frame),
          Report(std::format("{}", frame)));
  }
  Write("25-26", "stats.0025.json", Report("25"));
  Write("25-26", "stats.0026.json", Report("26"));
  Write("default", "beauty.exr", "");
  const std::vector<RunToJoin> runs = {Run("default", 1), Run("1-24", 24),
                                       Run("25-26", 2)};
  const auto joined = JoinRuns(runs);
  ASSERT_TRUE(joined.has_value()) << joined.error().message();
  ASSERT_EQ(joined->not_completed.size(), 2U);
  EXPECT_EQ(joined->not_completed.at(0).name, "default");
  EXPECT_EQ(joined->not_completed.at(0).written, FrameCount(0));
  EXPECT_EQ(joined->not_completed.at(0).frames, FrameCount(1));
  EXPECT_EQ(joined->not_completed.at(1).name, "1-24");
  EXPECT_EQ(joined->not_completed.at(1).written, FrameCount(20));
  EXPECT_EQ(joined->not_completed.at(1).frames, FrameCount(24));
}

// Without a stats file there is nothing to show, and a temporary file does not
// count. A directory that does not exist holds no stats file either.
TEST_F(StatsFilesTest, RefusesRunsWithNoStatsFile) {
  Write("1-2", "stats.0001.json.tmp", Report("1"));
  const std::vector<RunToJoin> runs = {Run("1-2", 2)};
  const auto joined = JoinRuns(runs);
  ASSERT_FALSE(joined.has_value());
  EXPECT_EQ(joined.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(joined.error().message().contains("hold no stats file"))
      << joined.error().message();
  EXPECT_FALSE(HasStatsFile(directory_ / "1-2"));
  EXPECT_FALSE(HasStatsFile(directory_ / "missing"));
}

// A file cut off in the middle is refused, and the error names it.
TEST_F(StatsFilesTest, RefusesAFileThatIsNotJson) {
  Write("default", "stats.json", R"({"schema":1,)");
  const std::vector<RunToJoin> runs = {Run("default", 1)};
  const auto joined = JoinRuns(runs);
  ASSERT_FALSE(joined.has_value());
  EXPECT_EQ(joined.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(joined.error().message().contains("stats.json' is not JSON"))
      << joined.error().message();
}

// The fields of another schema may mean something else. The file is refused,
// and the error names both schemas.
TEST_F(StatsFilesTest, RefusesAFileOfAnotherSchema) {
  Write("default", "stats.json", Report("null", 4));
  const std::vector<RunToJoin> runs = {Run("default", 1)};
  const auto joined = JoinRuns(runs);
  ASSERT_FALSE(joined.has_value());
  EXPECT_EQ(joined.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(joined.error().message().contains(
      "is of schema 4; this umbra reads schema 1"))
      << joined.error().message();
}

// A frame is found by its time code, "2". For one that is not there, the error
// lists those that are.
TEST_F(StatsFilesTest, FindsAFrameByItsName) {
  Write("1-2", "stats.0001.json", Report("1"));
  Write("1-2", "stats.0002.json", Report("2"));
  const std::vector<RunToJoin> runs = {Run("1-2", 2)};
  const auto joined = JoinRuns(runs);
  ASSERT_TRUE(joined.has_value()) << joined.error().message();
  const auto found = FindFrame(joined->frames, "2");
  ASSERT_TRUE(found.has_value()) << found.error().message();
  EXPECT_EQ(joined->frames.at(*found).path.filename(), "stats.0002.json");
  const auto missing = FindFrame(joined->frames, "3");
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().message(),
            "stats: the run has no frame 3; it has 1, 2");
}

}  // namespace
}  // namespace umbra::umbra
