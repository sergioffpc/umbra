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
#include <span>

#include "scratch_directory.h"
#include "umbra/core/error.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/session.h"
#include "umbra/resume/checkpoint_file.h"
#include "umbra/resume/resume.h"

namespace umbra::resume {
namespace {

using ::umbra::core::ErrorCode;

// Writes a file of a few bytes at `path`.
void WriteFile(const std::filesystem::path& path) {
  std::ofstream(path) << "bytes";
}

TEST(RunDirectoryTest, IsTheRootTheSceneAndTheSettings) {
  EXPECT_EQ(RunDirectory("renders", "shots/shot010.usda", "final"),
            std::filesystem::path("renders/shot010/final"));
  EXPECT_EQ(RunDirectory("/mnt/renders", "/shots/shot010.usdz", "default"),
            std::filesystem::path("/mnt/renders/shot010/default"));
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
  delegate::CheckpointProduct product{
      .file = "beauty.1001.exr",
      .resolution = {1, 1},
      .data_origin = {0, 0},
      .data_size = {1, 1},
      .samples_per_pixel = 4,
      .ranges = {{.first = 0, .end = 2}},
      .vars = {{.name = "color", .channels = 1, .means = {0.5F}}},
  };
  const std::array<delegate::CheckpointFrame, 1> frames = {{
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
  const auto completed = CheckCompletedRun(scratch.path(), "renders");
  ASSERT_FALSE(completed.has_value());
  EXPECT_TRUE(completed.error().message().contains("umbra render --resume"));
}

TEST(RunDirectoryTest, ACompletedRunHasNoCheckpoint) {
  const ScratchDirectory scratch;
  WriteFile(scratch.path() / "beauty.1001.exr");

  EXPECT_TRUE(CheckCompletedRun(scratch.path(), "renders").has_value());
  const auto missing = CheckCompletedRun(scratch.path() / "none", "renders");
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code(), ErrorCode::kInvalidArgument);
}

TEST(CheckFrameTokensTest, NeedsATokenInEveryProductOfSeveralFrames) {
  const std::array<delegate::PlannedProduct, 2> products = {{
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
