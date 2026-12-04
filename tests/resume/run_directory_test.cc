// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the run directory, include/umbra/resume/run_directory.h: the
// one directory a run writes into, which it starts in only empty or
// missing, empties for --overwrite, and continues for --resume when its
// checkpoint is there. A run directory decides which files are deleted, so
// it is right when one that holds files, a user's included, is refused
// without --overwrite; when emptying it deletes every entry, directories
// with what they hold, and nothing outside it, not even what a symlink in
// it points at; and when a directory is resumable exactly when it holds a
// checkpoint, which also tells `umbra encode` that its run has not
// completed.

#include "umbra/resume/run_directory.h"

#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "scratch_directory.h"
#include "umbra/core/error.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/render_product.h"
#include "umbra/resume/checkpoint_file.h"
#include "umbra/resume/resume.h"

namespace umbra::resume {
namespace {

using ::umbra::core::ErrorCode;

// Writes a file of a few bytes at `path`.
void WriteFile(const std::filesystem::path& path) {
  std::ofstream(path) << "bytes";
}

TEST(FramesNameTest, IsTheRangeAndTheStepWhenItIsNotOne) {
  EXPECT_EQ(FramesName(RunFrames{.first = 1, .last = 24, .step = 1}), "1-24");
  EXPECT_EQ(FramesName(RunFrames{.first = 1, .last = 24, .step = 2}), "1-24x2");
  EXPECT_EQ(FramesName(RunFrames{.first = 1001, .last = 1001, .step = 1}),
            "1001-1001");
  EXPECT_EQ(FramesName(RunFrames{.first = -5, .last = -1, .step = 0.5}),
            "-5--1x0.5");
  EXPECT_EQ(
      FramesName(RunFrames{.first = 12.5, .last = 100000000, .step = 0.25}),
      "12.5-100000000x0.25");
  EXPECT_EQ(FramesName(std::nullopt), "default");
}

TEST(FramesNameTest, ParsesBackToTheSameFrames) {
  for (const RunFrames frames : {
           RunFrames{.first = 1, .last = 24, .step = 1},
           RunFrames{.first = 25, .last = 48, .step = 2},
           RunFrames{.first = -5, .last = -1, .step = 0.5},
           RunFrames{.first = -3, .last = 4, .step = 1},
           RunFrames{.first = 0.1, .last = 0.3, .step = 0.1},
       }) {
    const auto parsed = ParseFramesName(FramesName(frames));
    ASSERT_TRUE(parsed.has_value()) << FramesName(frames);
    EXPECT_EQ(*parsed, frames) << FramesName(frames);
  }
}

TEST(FramesNameTest, TakesOnlyTheNameItWouldGive) {
  for (const std::string_view name :
       {"", "default", "1", "1-", "-1", "1-24x", "1-24x1", "01-24", "1-24x2.0",
        "24-1", "1-24x0", "1-24x-2", "1.0-24", "1e3-2e3", "a-b", "beauty.mp4",
        "1-24 ", "1..24"}) {
    EXPECT_FALSE(ParseFramesName(name).has_value()) << name;
  }
}

TEST(RunDirectoryTest, IsTheRootTheSceneTheSettingsAndTheFrames) {
  EXPECT_EQ(SettingsDirectory("renders", "shots/shot010.usda", "final"),
            std::filesystem::path("renders/shot010/final"));
  EXPECT_EQ(RunDirectory("renders", "shots/shot010.usda", "final",
                         RunFrames{.first = 1, .last = 24, .step = 1}),
            std::filesystem::path("renders/shot010/final/1-24"));
  EXPECT_EQ(RunDirectory("/mnt/renders", "/shots/shot010.usdz", "default",
                         RunFrames{.first = 1, .last = 240, .step = 2}),
            std::filesystem::path("/mnt/renders/shot010/default/1-240x2"));
  EXPECT_EQ(RunDirectory("renders", "still.usda", "final", std::nullopt),
            std::filesystem::path("renders/still/final/default"));
}

TEST(RunDirectoryTest, StartsInAMissingOrEmptyDirectory) {
  const ScratchDirectory scratch;

  EXPECT_TRUE(CheckRunDirectory(scratch.path() / "missing", Overwrite::kNo)
                  .has_value());
  EXPECT_TRUE(CheckRunDirectory(scratch.path(), Overwrite::kNo).has_value());
}

TEST(RunDirectoryTest, RefusesADirectoryThatHoldsFiles) {
  const ScratchDirectory scratch;
  WriteFile(scratch.path() / "notes.txt");

  const auto checked = CheckRunDirectory(scratch.path(), Overwrite::kNo);
  const auto prepared = PrepareRunDirectory(scratch.path(), Overwrite::kNo);

  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(checked.error().message().contains("--overwrite"));
  ASSERT_FALSE(prepared.has_value());
  EXPECT_EQ(prepared.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(std::filesystem::exists(scratch.path() / "notes.txt"));
}

TEST(RunDirectoryTest, RefusesAFileForADirectory) {
  const ScratchDirectory scratch;
  WriteFile(scratch.path() / "final");

  const auto checked =
      CheckRunDirectory(scratch.path() / "final", Overwrite::kYes);

  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code(), ErrorCode::kUnavailable);
}

TEST(RunDirectoryTest, CheckingLeavesTheDirectoryAsItIs) {
  const ScratchDirectory scratch;
  WriteFile(scratch.path() / "beauty.1001.exr");

  ASSERT_TRUE(CheckRunDirectory(scratch.path(), Overwrite::kYes).has_value());
  EXPECT_TRUE(std::filesystem::exists(scratch.path() / "beauty.1001.exr"));
  ASSERT_TRUE(CheckRunDirectory(scratch.path() / "missing", Overwrite::kNo)
                  .has_value());
  EXPECT_FALSE(std::filesystem::exists(scratch.path() / "missing"));
}

TEST(RunDirectoryTest, CreatesAMissingDirectoryWithItsParents) {
  const ScratchDirectory scratch;
  const std::filesystem::path directory =
      scratch.path() / "renders" / "shot010" / "final";

  ASSERT_TRUE(PrepareRunDirectory(directory, Overwrite::kNo).has_value());

  EXPECT_TRUE(std::filesystem::is_directory(directory));
  EXPECT_TRUE(std::filesystem::is_empty(directory));
}

TEST(RunDirectoryTest, EmptyingRemovesItsEntriesAndNothingOutsideIt) {
  const ScratchDirectory scratch;
  const std::filesystem::path directory = scratch.path() / "final";
  const std::filesystem::path outside = scratch.path() / "outside";
  std::filesystem::create_directories(directory / "beauty");
  std::filesystem::create_directories(outside);
  WriteFile(directory / "beauty" / "beauty.1001.exr");
  WriteFile(directory / "checkpoint");
  WriteFile(directory / "stats.jsonl");
  WriteFile(outside / "keep.exr");
  WriteFile(scratch.path() / "beside.exr");
  // A symlink in the run directory to a directory outside it: the link is
  // an entry, and goes; what it points at is not, and stays.
  std::filesystem::create_directory_symlink(outside, directory / "link");

  ASSERT_TRUE(PrepareRunDirectory(directory, Overwrite::kYes).has_value());

  EXPECT_TRUE(std::filesystem::is_directory(directory));
  EXPECT_TRUE(std::filesystem::is_empty(directory));
  EXPECT_TRUE(std::filesystem::exists(outside / "keep.exr"));
  EXPECT_TRUE(std::filesystem::exists(scratch.path() / "beside.exr"));
}

TEST(RunDirectoryTest, ResumesOnlyADirectoryWithACheckpoint) {
  const ScratchDirectory scratch;
  WriteFile(scratch.path() / "beauty.1001.exr");

  const auto without = CheckResumable(scratch.path());
  ASSERT_FALSE(without.has_value());
  EXPECT_EQ(without.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_FALSE(CheckResumable(scratch.path() / "missing").has_value());
}

TEST(RunDirectoryTest, ADirectoryWithACheckpointIsWhatAResumeContinues) {
  const ScratchDirectory scratch;
  const std::filesystem::path checkpoint = scratch.path() / kCheckpointFile;
  render::CheckpointProduct product{
      .file = "beauty.1001.exr",
      .resolution = {1, 1},
      .data_origin = {0, 0},
      .data_size = {1, 1},
      .samples_per_pixel = 4,
      .ranges = {{.first = 0, .end = 2}},
      .vars = {{.name = "color", .channels = 1, .means = {0.5F}}},
  };
  const std::array<render::CheckpointFrame, 1> frames = {{
      {.frame = 1001.0, .products = {product}, .files = {}},
  }};
  const CheckpointIdentity identity{
      .umbra = "1.4.0",
      .commit = "8bf805a",
      .scene = "/shots/shot010.usda",
      .settings = "/Render/final",
      .layers = {},
  };
  ASSERT_TRUE(
      WriteCheckpoint(checkpoint.string(), identity, frames).has_value());

  // A new run refuses it; --resume continues the run whose checkpoint it
  // holds, keeping its files; `umbra encode` refuses a run not completed.
  EXPECT_FALSE(CheckRunDirectory(scratch.path(), Overwrite::kNo).has_value());
  ASSERT_TRUE(CheckResumable(scratch.path()).has_value());
  const auto stored = ReadCheckpoint(checkpoint.string());
  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  EXPECT_TRUE(CheckSameRun(*stored, identity).has_value());
}

// Makes the run directory `name` in `settings`, holding one frame.
std::filesystem::path MakeRun(const std::filesystem::path& settings,
                              std::string_view name) {
  const std::filesystem::path run = settings / name;
  std::filesystem::create_directories(run);
  WriteFile(run / "beauty.0001.exr");
  return run;
}

TEST(CompletedRunsTest, AreTheRunDirectoriesOfFramesInTheirOrder) {
  const ScratchDirectory scratch;
  const std::filesystem::path late = MakeRun(scratch.path(), "100-148");
  const std::filesystem::path early = MakeRun(scratch.path(), "1-24");
  const std::filesystem::path middle = MakeRun(scratch.path(), "25-99x2");
  // Neither a still's run nor a movie nor a directory of a user's is a run
  // of frames.
  MakeRun(scratch.path(), "default");
  MakeRun(scratch.path(), "01-24");
  WriteFile(scratch.path() / "beauty.mp4");

  const auto runs = CompletedRuns(scratch.path(), "renders");

  ASSERT_TRUE(runs.has_value()) << runs.error().message();
  EXPECT_EQ(*runs, (std::vector{early, middle, late}));
}

TEST(CompletedRunsTest, RefusesARunThatHasNotCompleted) {
  const ScratchDirectory scratch;
  MakeRun(scratch.path(), "1-24");
  const std::filesystem::path suspended = MakeRun(scratch.path(), "25-48");
  WriteFile(suspended / kCheckpointFile);

  const auto runs = CompletedRuns(scratch.path(), "renders");

  ASSERT_FALSE(runs.has_value());
  EXPECT_EQ(runs.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(runs.error().message().contains(suspended.string()));
  EXPECT_TRUE(runs.error().message().contains("umbra render --resume"));
}

TEST(CompletedRunsTest, RefusesASettingsDirectoryWithoutARunOfFrames) {
  const ScratchDirectory scratch;

  const auto missing = CompletedRuns(scratch.path() / "none", "renders");
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(missing.error().message().contains("renders"));

  MakeRun(scratch.path(), "default");
  const auto still = CompletedRuns(scratch.path(), "renders");
  ASSERT_FALSE(still.has_value());
  EXPECT_EQ(still.error().code(), ErrorCode::kInvalidArgument);
}

TEST(CheckFrameTokensTest, NeedsATokenInEveryProductOfSeveralFrames) {
  const std::array<render::PlannedProduct, 2> products = {{
      {.path = "/Render/beauty", .name = "beauty.$F4.exr", .vars = {}},
      {.path = "/Render/depth", .name = "depth.exr", .vars = {}},
  }};

  EXPECT_TRUE(CheckFrameTokens(products, 1).has_value());
  const auto checked = CheckFrameTokens(products, 2);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(checked.error().message().contains("/Render/depth"));
  EXPECT_TRUE(CheckFrameTokens(std::span(products).first(1), 240).has_value());
}

}  // namespace
}  // namespace umbra::resume
