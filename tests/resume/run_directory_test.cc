// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the run directory, include/umbra/resume/run_directory.h: the
// one directory a run writes into, whose contents decide what the run
// does. It is right when a missing or empty directory renders from the
// start; when one that holds a checkpoint resumes, which also tells
// `umbra encode` that its run has not completed; and when any other, a
// user's files included, is refused, named and left as it is, since umbra
// never deletes what it cannot tell is its own.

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

TEST(RunDirectoryTest, AMissingOrEmptyDirectoryRendersFromTheStart) {
  const ScratchDirectory scratch;

  const auto missing = ClassifyRunDirectory(scratch.path() / "missing");
  const auto empty = ClassifyRunDirectory(scratch.path());

  ASSERT_TRUE(missing.has_value()) << missing.error().message();
  EXPECT_EQ(*missing, RunDirectoryState::kEmpty);
  ASSERT_TRUE(empty.has_value()) << empty.error().message();
  EXPECT_EQ(*empty, RunDirectoryState::kEmpty);
  // Classifying creates nothing.
  EXPECT_FALSE(std::filesystem::exists(scratch.path() / "missing"));
}

// Whatever it holds, a frame, a frame's report, a user's file or a
// directory, umbra does not tell an earlier run's files from others: with
// no checkpoint, the directory is refused, named, left as it is, and the
// error says to remove it.
TEST(RunDirectoryTest, FilesWithoutACheckpointAreRefusedAndKept) {
  for (const std::string_view entry :
       {"beauty.0001.exr", "stats.0001.json", "notes.txt", "beauty"}) {
    const ScratchDirectory scratch;
    const std::filesystem::path directory = scratch.path() / "1-24";
    std::filesystem::create_directories(directory);
    if (entry == "beauty") {
      std::filesystem::create_directory(directory / entry);
    } else {
      WriteFile(directory / entry);
    }

    const auto classified = ClassifyRunDirectory(directory);

    ASSERT_FALSE(classified.has_value()) << entry;
    EXPECT_EQ(classified.error().code(), ErrorCode::kInvalidArgument);
    const std::string_view message = classified.error().message();
    EXPECT_TRUE(message.contains("no checkpoint")) << message;
    EXPECT_TRUE(message.ends_with(RemoveToRenderAgain(directory))) << message;
    EXPECT_TRUE(std::filesystem::exists(directory / entry)) << entry;
  }
}

// `umbra encode` says to remove a movie in the words a run directory's
// refusal uses.
TEST(RunDirectoryTest, EncodeSaysToRemoveItsMoviesAsRenderDoesItsDirectory) {
  EXPECT_EQ(RemoveToRenderAgain("renders/shot010/final/1-24"),
            "remove 'renders/shot010/final/1-24' to render again");
  const std::array<std::filesystem::path, 1> one = {"final/beauty.mp4"};
  EXPECT_EQ(RemoveToEncodeAgain(one),
            "remove 'final/beauty.mp4' to encode it again");
  const std::array<std::filesystem::path, 2> two = {"final/beauty.mp4",
                                                    "final/albedo.mp4"};
  EXPECT_EQ(RemoveToEncodeAgain(two),
            "remove 'final/beauty.mp4', 'final/albedo.mp4' to encode them "
            "again");
}

TEST(RunDirectoryTest, RefusesAFileForADirectory) {
  const ScratchDirectory scratch;
  WriteFile(scratch.path() / "final");

  const auto classified = ClassifyRunDirectory(scratch.path() / "final");

  ASSERT_FALSE(classified.has_value());
  EXPECT_EQ(classified.error().code(), ErrorCode::kUnavailable);
}

// A directory named `checkpoint` is not a checkpoint: no run can resume
// from it.
TEST(RunDirectoryTest, ACheckpointThatIsADirectoryIsRefused) {
  const ScratchDirectory scratch;
  std::filesystem::create_directory(scratch.path() / kCheckpointFile);

  const auto classified = ClassifyRunDirectory(scratch.path());

  ASSERT_FALSE(classified.has_value());
  EXPECT_EQ(classified.error().code(), ErrorCode::kInvalidArgument);
}

TEST(RunDirectoryTest, CreatesAMissingDirectoryWithItsParents) {
  const ScratchDirectory scratch;
  const std::filesystem::path directory =
      scratch.path() / "renders" / "shot010" / "final";

  ASSERT_TRUE(CreateRunDirectory(directory).has_value());
  EXPECT_TRUE(std::filesystem::is_directory(directory));
  EXPECT_TRUE(std::filesystem::is_empty(directory));
  // One that exists is kept as it is.
  WriteFile(directory / kCheckpointFile);
  ASSERT_TRUE(CreateRunDirectory(directory).has_value());
  EXPECT_TRUE(std::filesystem::exists(directory / kCheckpointFile));
}

TEST(RunDirectoryTest, ADirectoryWithACheckpointResumes) {
  const ScratchDirectory scratch;
  const std::filesystem::path checkpoint = scratch.path() / kCheckpointFile;
  render::CheckpointProduct product{
      .file = "beauty.1001.exr",
      .resolution = {1, 1},
      .data_origin = {0, 0},
      .data_size = {1, 1},
      .samples_per_pixel = 4,
      .ranges = {{.first = 0, .end = 2}},
      .samples = {2.0F},
      .vars = {{.name = "color", .channels = 1, .means = {0.5F}}},
  };
  const render::CheckpointFrame frame{
      .time_code = 1001.0, .products = {product}, .files = {}};
  const CheckpointIdentity identity{
      .umbra = "1.4.0",
      .commit = "8bf805a",
      .scene = "/shots/shot010.usda",
      .settings = "/Render/final",
      .layers = {},
  };
  ASSERT_TRUE(
      WriteCheckpoint(checkpoint.string(), identity, frame).has_value());
  // The frames written before the checkpoint stay beside it.
  WriteFile(scratch.path() / "beauty.1000.exr");

  // The run whose checkpoint it holds continues, keeping its files;
  // `umbra encode` refuses a run not completed.
  const auto classified = ClassifyRunDirectory(scratch.path());
  ASSERT_TRUE(classified.has_value()) << classified.error().message();
  EXPECT_EQ(*classified, RunDirectoryState::kResumable);
  EXPECT_TRUE(std::filesystem::exists(scratch.path() / "beauty.1000.exr"));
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
  EXPECT_TRUE(runs.error().message().contains("'umbra render'"));
  EXPECT_FALSE(runs.error().message().contains("--resume"));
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
