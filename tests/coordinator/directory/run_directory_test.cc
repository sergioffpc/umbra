// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the run directory, the one directory that a run writes into
// (include/umbra/coordinator/directory/run_directory.h). Its path follows from
// what the run renders, and its contents decide what the run does. The module
// is right when:
// - the frames give the directory its name, and the name gives back the same
//   frames. So `umbra encode` and `umbra stats` recognize a run directory by
//   its name alone;
// - a missing or empty directory renders from the start;
// - a directory that holds a checkpoint, the file from which a stopped run goes
//   on, resumes. The checkpoint also tells `umbra encode` that its frame is not
//   finished;
// - any other directory is refused, and left as it is. The error names it.
//   umbra cannot tell whose files they are, so it must not delete them;
// - a run is refused when the file of a product would lie outside the
//   directory;
// - a run whose frames would write a product to the same file is refused, since
//   the later frame would replace the earlier.

#include "umbra/coordinator/directory/run_directory.h"

#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "../checkpoint/scratch_directory.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/checkpoint/checkpoint_file.h"
#include "umbra/coordinator/checkpoint/resume.h"
#include "umbra/shared/film/zone_passes.h"
#include "umbra/shared/metric/device_kind.h"
#include "umbra/shared/product/crop.h"
#include "umbra/shared/product/image_tiles.h"
#include "umbra/shared/product/render_product.h"

namespace umbra::coordinator::directory {
namespace {

using ::umbra::base::core::ErrorCode;

// Writes a file of a few bytes at `path`.
void WriteFile(const std::filesystem::path& path) {
  std::ofstream(path) << "bytes";
}

// A run directory's name is the range of frames, then the step when the
// step is not 1. The cases cover a range, a step, a single frame and
// negative time codes.
TEST(FramesNameTest, IsTheRangeAndTheStepWhenItIsNotOne) {
  EXPECT_EQ(FramesName(RunFrames{.first = base::quantity::TimeCode(1),
                                 .last = base::quantity::TimeCode(24),
                                 .step = base::quantity::TimeCodeInterval(1)}),
            "1-24");
  EXPECT_EQ(FramesName(RunFrames{.first = base::quantity::TimeCode(1),
                                 .last = base::quantity::TimeCode(24),
                                 .step = base::quantity::TimeCodeInterval(2)}),
            "1-24x2");
  EXPECT_EQ(FramesName(RunFrames{.first = base::quantity::TimeCode(1001),
                                 .last = base::quantity::TimeCode(1001),
                                 .step = base::quantity::TimeCodeInterval(1)}),
            "1001-1001");
  EXPECT_EQ(
      FramesName(RunFrames{.first = base::quantity::TimeCode(-5),
                           .last = base::quantity::TimeCode(-1),
                           .step = base::quantity::TimeCodeInterval(0.5)}),
      "-5--1x0.5");
  EXPECT_EQ(
      FramesName(RunFrames{.first = base::quantity::TimeCode(12.5),
                           .last = base::quantity::TimeCode(100000000),
                           .step = base::quantity::TimeCodeInterval(0.25)}),
      "12.5-100000000x0.25");
  EXPECT_EQ(FramesName(std::nullopt), "default");
}

// ParseFramesName reads every name FramesName writes back to the same
// frames. The cases include negative and fractional time codes.
TEST(FramesNameTest, ParsesBackToTheSameFrames) {
  for (const RunFrames frames : {
           RunFrames{.first = base::quantity::TimeCode(1),
                     .last = base::quantity::TimeCode(24),
                     .step = base::quantity::TimeCodeInterval(1)},
           RunFrames{.first = base::quantity::TimeCode(25),
                     .last = base::quantity::TimeCode(48),
                     .step = base::quantity::TimeCodeInterval(2)},
           RunFrames{.first = base::quantity::TimeCode(-5),
                     .last = base::quantity::TimeCode(-1),
                     .step = base::quantity::TimeCodeInterval(0.5)},
           RunFrames{.first = base::quantity::TimeCode(-3),
                     .last = base::quantity::TimeCode(4),
                     .step = base::quantity::TimeCodeInterval(1)},
           RunFrames{.first = base::quantity::TimeCode(0.1),
                     .last = base::quantity::TimeCode(0.3),
                     .step = base::quantity::TimeCodeInterval(0.1)},
       }) {
    const auto parsed = ParseFramesName(FramesName(frames));
    ASSERT_TRUE(parsed.has_value()) << FramesName(frames);
    EXPECT_EQ(*parsed, frames) << FramesName(frames);
  }
}

// ParseFramesName takes no name that FramesName would not write. The cases
// are other spellings of frames, ranges that run backward, and names of
// other things.
TEST(FramesNameTest, TakesOnlyTheNameItWouldGive) {
  for (const std::string_view name :
       {"", "default", "1", "1-", "-1", "1-24x", "1-24x1", "01-24", "1-24x2.0",
        "24-1", "1-24x0", "1-24x-2", "1.0-24", "1e3-2e3", "a-b", "beauty.mp4",
        "1-24 ", "1..24"}) {
    EXPECT_FALSE(ParseFramesName(name).has_value()) << name;
  }
}

// A run directory's path joins the root, the scene file's name without its
// extension, the settings and the frames. The cases are a relative and an
// absolute root.
TEST(RunDirectoryTest, IsTheRootTheSceneTheSettingsAndTheFrames) {
  EXPECT_EQ(SettingsDirectory("output", "shots/shot010.usda", "final"),
            std::filesystem::path("output/shot010/final"));
  EXPECT_EQ(RunDirectory("output", "shots/shot010.usda", "final",
                         RunFrames{.first = base::quantity::TimeCode(1),
                                   .last = base::quantity::TimeCode(24),
                                   .step = base::quantity::TimeCodeInterval(1)},
                         std::nullopt),
            std::filesystem::path("output/shot010/final/1-24"));
  EXPECT_EQ(RunDirectory("/mnt/renders", "/shots/shot010.usdz", "default",
                         RunFrames{.first = base::quantity::TimeCode(1),
                                   .last = base::quantity::TimeCode(240),
                                   .step = base::quantity::TimeCodeInterval(2)},
                         std::nullopt),
            std::filesystem::path("/mnt/renders/shot010/default/1-240x2"));
  EXPECT_EQ(
      RunDirectory("output", "still.usda", "final", std::nullopt, std::nullopt),
      std::filesystem::path("output/still/final/default"));
}

// A run with a crop has a directory of its own: the frames' name, then .crop-
// and the crop as --crop gives it. A negative offset keeps its sign.
TEST(RunDirectoryTest, ACropEndsTheNameOfItsOwnDirectory) {
  EXPECT_EQ(
      RunDirectory(
          "output", "shots/shot010.usda", "final",
          RunFrames{.first = base::quantity::TimeCode(1),
                    .last = base::quantity::TimeCode(24),
                    .step = base::quantity::TimeCodeInterval(1)},
          shared::product::Crop{.size = {256, 256}, .offset = {812, 440}}),
      std::filesystem::path("output/shot010/final/1-24.crop-256x256+812+440"));
  EXPECT_EQ(
      RunDirectory("output", "still.usda", "final", std::nullopt,
                   shared::product::Crop{.size = {37, 21}, .offset = {-13, 7}}),
      std::filesystem::path("output/still/final/default.crop-37x21-13+7"));
}

// The directory of a crop is no run of frames, so the runs of a settings'
// directory, which umbra encode and umbra stats read, leave it out.
TEST(RunDirectoryTest, TheRunsOfASettingsDirectoryLeaveOutACrop) {
  EXPECT_EQ(ParseFramesName("1-24.crop-256x256+812+440"), std::nullopt);
  EXPECT_EQ(ParseFramesName("default.crop-37x21-13+7"), std::nullopt);
}

// A missing or an empty directory renders from the start, and classifying
// it creates nothing.
TEST(RunDirectoryTest, AMissingOrEmptyDirectoryRendersFromTheStart) {
  const checkpoint::ScratchDirectory scratch;

  const auto missing = ClassifyRunDirectory(scratch.path() / "missing");
  const auto empty = ClassifyRunDirectory(scratch.path());

  ASSERT_TRUE(missing.has_value()) << missing.error().message();
  EXPECT_EQ(*missing, RunDirectoryState::kEmpty);
  ASSERT_TRUE(empty.has_value()) << empty.error().message();
  EXPECT_EQ(*empty, RunDirectoryState::kEmpty);
  // Classifying creates nothing.
  EXPECT_FALSE(std::filesystem::exists(scratch.path() / "missing"));
}

// A directory with files and no checkpoint is refused, and left as it is. The
// error names the directory, and says to remove it. The cases are a frame, a
// frame's report, a user's file and a subdirectory, since umbra cannot tell an
// earlier run's files from others.
TEST(RunDirectoryTest, FilesWithoutACheckpointAreRefusedAndKept) {
  for (const std::string_view entry :
       {"beauty.0001.exr", "stats.0001.json", "notes.txt", "beauty"}) {
    const checkpoint::ScratchDirectory scratch;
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

// A refusal of a run directory ends with the advice to remove it, naming it.
TEST(RunDirectoryTest, SaysToRemoveARunDirectoryToRenderAgain) {
  EXPECT_EQ(RemoveToRenderAgain("output/shot010/final/1-24"),
            "remove 'output/shot010/final/1-24' to render again");
}

// A run directory must be a directory. A regular file at its path is
// refused.
TEST(RunDirectoryTest, RefusesAFileForADirectory) {
  const checkpoint::ScratchDirectory scratch;
  WriteFile(scratch.path() / "final");

  const auto classified = ClassifyRunDirectory(scratch.path() / "final");

  ASSERT_FALSE(classified.has_value());
  EXPECT_EQ(classified.error().code(), ErrorCode::kUnavailable);
}

// A directory named `checkpoint` is not a checkpoint, since no run can
// resume from it. The run directory that holds it is refused.
TEST(RunDirectoryTest, ACheckpointThatIsADirectoryIsRefused) {
  const checkpoint::ScratchDirectory scratch;
  std::filesystem::create_directory(scratch.path() / "checkpoint");

  const auto classified = ClassifyRunDirectory(scratch.path());

  ASSERT_FALSE(classified.has_value());
  EXPECT_EQ(classified.error().code(), ErrorCode::kInvalidArgument);
}

// The checkpoint of a frame is named after its time code, as the frame's stats
// file is. A frame at the default time has no number.
TEST(CheckpointFileNameTest, HoldsTheNumberOfTheFrame) {
  EXPECT_EQ(CheckpointFileName(std::nullopt), "checkpoint");
  EXPECT_EQ(CheckpointFileName(base::quantity::TimeCode(12)),
            "checkpoint.0012");
  EXPECT_EQ(CheckpointFileName(base::quantity::TimeCode(12.5)),
            "checkpoint.0012.5");
  EXPECT_EQ(CheckpointFileName(base::quantity::TimeCode(-0.5)),
            "checkpoint.-000.5");
}

// CheckpointsIn finds the checkpoint of every frame, and nothing else. The
// cases left out are a checkpoint cut short as it was written, a name that
// umbra does not write, a directory and an image.
TEST(CheckpointsInTest, AreTheCheckpointsOfTheFrames) {
  const checkpoint::ScratchDirectory scratch;
  for (const std::string_view name : {
           "checkpoint.0002",
           "checkpoint.0001.5",
           "checkpoint.-001",
           "checkpoint.0003.tmp",
           "checkpoint.4",
           "checkpoint.txt",
           "beauty.0001.exr",
       }) {
    WriteFile(scratch.path() / name);
  }
  std::filesystem::create_directory(scratch.path() / "checkpoint.0005");

  const auto found = CheckpointsIn(scratch.path());

  ASSERT_TRUE(found.has_value()) << found.error().message();
  EXPECT_EQ(*found, (std::vector{scratch.path() / "checkpoint.-001",
                                 scratch.path() / "checkpoint.0001.5",
                                 scratch.path() / "checkpoint.0002"}));
}

// CreateRunDirectory creates a missing directory with its parents, and
// keeps an existing one as it is.
TEST(RunDirectoryTest, CreatesAMissingDirectoryWithItsParents) {
  const checkpoint::ScratchDirectory scratch;
  const std::filesystem::path directory =
      scratch.path() / "output" / "shot010" / "final";

  ASSERT_TRUE(CreateRunDirectory(directory).has_value());
  EXPECT_TRUE(std::filesystem::is_directory(directory));
  EXPECT_TRUE(std::filesystem::is_empty(directory));
  // A directory that exists keeps what it holds.
  WriteFile(directory / "checkpoint");
  ASSERT_TRUE(CreateRunDirectory(directory).has_value());
  EXPECT_TRUE(std::filesystem::exists(directory / "checkpoint"));
}

// A directory with a checkpoint resumes, and keeps the frames beside the
// checkpoint. The case writes a real checkpoint, and reads it back as the
// same run.
TEST(RunDirectoryTest, ADirectoryWithACheckpointResumes) {
  const checkpoint::ScratchDirectory scratch;
  const std::filesystem::path checkpoint = scratch.path() / "checkpoint.1001";
  checkpoint::CheckpointProduct product{
      .file = "beauty.1001.exr",
      .resolution = {1, 1},
      .data_origin = {0, 0},
      .data_size = {1, 1},
      .samples_per_pixel = base::quantity::SampleCount(4),
      .passes =
          shared::film::ZonePasses({.first = base::quantity::ImageTileIndex(0),
                                    .end = base::quantity::ImageTileIndex(1)},
                                   base::quantity::PassCount(2)),
      .view = {},
      .samples = {2.0F},
      .vars = {{.name = "color",
                .channels = base::quantity::ChannelCount(1),
                .means = {0.5F}}},
  };
  const checkpoint::CheckpointFrame frame{
      .time_code = base::quantity::TimeCode(1001.0),
      .products = {product},
      .files = {}};
  const checkpoint::CheckpointIdentity identity{
      .build = {.version = "1.4.0", .commit = "8bf805a"},
      .scene = "/shots/shot010.usda",
      .settings = "/Render/final",
      .kind = shared::metric::DeviceKind::kCpu,
      .layers = {},
      .color_config = {},
  };
  ASSERT_TRUE(checkpoint::WriteCheckpoint(checkpoint.string(), identity, frame)
                  .has_value());
  // The frames written before the checkpoint stay beside it.
  WriteFile(scratch.path() / "beauty.1000.exr");

  // The run of the checkpoint continues, and keeps its files.
  const auto classified = ClassifyRunDirectory(scratch.path());
  ASSERT_TRUE(classified.has_value()) << classified.error().message();
  EXPECT_EQ(*classified, RunDirectoryState::kResumable);
  EXPECT_TRUE(std::filesystem::exists(scratch.path() / "beauty.1000.exr"));
  const auto stored = checkpoint::ReadCheckpoint(checkpoint.string());
  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  EXPECT_TRUE(checkpoint::CheckSameRun(*stored, identity).has_value());
}

// Makes the run directory `name` in `settings`, with one frame in it.
std::filesystem::path MakeRun(const std::filesystem::path& settings,
                              std::string_view name) {
  const std::filesystem::path run = settings / name;
  std::filesystem::create_directories(run);
  WriteFile(run / "beauty.0001.exr");
  return run;
}

// RunsOfFrames lists the run directories of frames, sorted by their
// frames. The case sorts "100-148" after "25-99x2", where a sort of the names
// as text puts it before. It leaves out a run of the default time, a movie and
// a name that FramesName does not write.
TEST(RunsOfFramesTest, AreTheRunDirectoriesOfFramesInTheirOrder) {
  const checkpoint::ScratchDirectory scratch;
  const std::filesystem::path late = MakeRun(scratch.path(), "100-148");
  const std::filesystem::path early = MakeRun(scratch.path(), "1-24");
  const std::filesystem::path middle = MakeRun(scratch.path(), "25-99x2");
  // The default time's run, a user's directory and a movie are not runs of
  // frames.
  MakeRun(scratch.path(), "default");
  MakeRun(scratch.path(), "01-24");
  WriteFile(scratch.path() / "beauty.mp4");

  const auto runs = RunsOfFrames(scratch.path(), "output", "umbra render");

  ASSERT_TRUE(runs.has_value()) << runs.error().message();
  std::vector<std::filesystem::path> directories;
  for (const FoundRun& run : *runs) {
    EXPECT_TRUE(run.frames.has_value()) << run.directory;
    directories.push_back(run.directory);
  }
  EXPECT_EQ(directories, (std::vector{early, middle, late}));
}

// RunsOfFrames lists a run that holds checkpoints, and names each of them. Its
// frames may have images to see, so the caller decides whether they make a
// movie.
TEST(RunsOfFramesTest, ListARunWithTheCheckpointsItHolds) {
  const checkpoint::ScratchDirectory scratch;
  MakeRun(scratch.path(), "1-24");
  const std::filesystem::path unfinished = MakeRun(scratch.path(), "25-48");
  WriteFile(unfinished / "checkpoint.0026");
  WriteFile(unfinished / "checkpoint.0025");

  const auto runs = RunsOfFrames(scratch.path(), "output", "umbra render");

  ASSERT_TRUE(runs.has_value()) << runs.error().message();
  ASSERT_EQ(runs->size(), 2U);
  EXPECT_TRUE(runs->front().checkpoints.empty());
  EXPECT_EQ(runs->back().checkpoints,
            (std::vector{unfinished / "checkpoint.0025",
                         unfinished / "checkpoint.0026"}));
}

// RunsOfFrames refuses a settings' directory with no run of frames,
// and names the command that renders it. The cases are a missing directory, and
// one that holds only the run of the default time.
TEST(RunsOfFramesTest, RefusesASettingsDirectoryWithoutARunOfFrames) {
  const checkpoint::ScratchDirectory scratch;

  const auto missing = RunsOfFrames(scratch.path() / "none", "output",
                                    "umbra render shot010.usda");
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(missing.error().message().contains("output"));
  EXPECT_TRUE(
      missing.error().message().contains("with 'umbra render shot010.usda'"));

  MakeRun(scratch.path(), "default");
  const auto still = RunsOfFrames(scratch.path(), "output", "umbra render");
  ASSERT_FALSE(still.has_value());
  EXPECT_EQ(still.error().code(), ErrorCode::kInvalidArgument);
}

// RunsIn lists every run directory, the default time's first, then the
// runs of frames by their frames. Each says whether its run has completed, as
// far as its checkpoint tells. A movie and a name FramesName would not write
// are left out.
TEST(RunsInTest, AreEveryRunDirectoryWithItsProgress) {
  const checkpoint::ScratchDirectory scratch;
  const std::filesystem::path late = MakeRun(scratch.path(), "100-148");
  const std::filesystem::path early = MakeRun(scratch.path(), "1-24");
  const std::filesystem::path still = MakeRun(scratch.path(), "default");
  WriteFile(late / "checkpoint.0112");
  MakeRun(scratch.path(), "01-24");
  WriteFile(scratch.path() / "beauty.mp4");

  const auto runs = RunsIn(scratch.path());

  ASSERT_TRUE(runs.has_value()) << runs.error().message();
  ASSERT_EQ(runs->size(), 3U);
  EXPECT_EQ(runs->at(0).directory, still);
  EXPECT_EQ(runs->at(0).frames, std::nullopt);
  EXPECT_EQ(runs->at(0).progress(), RunProgress::kCompleted);
  EXPECT_EQ(runs->at(1).directory, early);
  EXPECT_EQ(runs->at(1).frames,
            (RunFrames{.first = base::quantity::TimeCode(1.0),
                       .last = base::quantity::TimeCode(24.0)}));
  EXPECT_EQ(runs->at(1).progress(), RunProgress::kCompleted);
  EXPECT_EQ(runs->at(2).directory, late);
  EXPECT_EQ(runs->at(2).progress(), RunProgress::kNotCompleted);
}

// RunsIn finds no run in a settings' directory that does not exist.
TEST(RunsInTest, AreNoneInAMissingDirectory) {
  const checkpoint::ScratchDirectory scratch;

  const auto runs = RunsIn(scratch.path() / "none");

  ASSERT_TRUE(runs.has_value()) << runs.error().message();
  EXPECT_TRUE(runs->empty());
}

// The frames two run directories hold are listed with both directories,
// the first ten named and the rest counted.
TEST(HeldTwiceListTest, NamesEachFrameAndItsTwoDirectories) {
  const std::vector<FrameHeldTwice> one = {
      {.name = "beauty.0002.exr", .first = "out/1-2", .second = "out/2-3"}};
  EXPECT_EQ(HeldTwiceList(one), "'beauty.0002.exr' in 'out/1-2' and 'out/2-3'");

  const std::vector<FrameHeldTwice> many(
      12, {.name = "stats.0002.json", .first = "a", .second = "b"});
  EXPECT_TRUE(HeldTwiceList(many).ends_with("'a' and 'b'; and 2 more"))
      << HeldTwiceList(many);
}

// Every product is checked, and the error names the one whose file leads out of
// the run directory. A run without products writes the image that umbra names.
TEST(CheckProductFilesTest, RefusesAProductThatLeadsOut) {
  const std::array<shared::product::PlannedProduct, 2> products = {{
      {.path = "/Render/beauty", .name = "color/beauty.$F4.exr", .vars = {}},
      {.path = "/Render/depth", .name = "/mnt/shots/depth.$F4.exr", .vars = {}},
  }};

  EXPECT_TRUE(CheckProductFiles({}).has_value());
  EXPECT_TRUE(CheckProductFiles(std::span(products).first(1)).has_value());
  const auto checked = CheckProductFiles(products);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(checked.error().message().contains("/Render/depth"))
      << checked.error().message();
}

// The time codes of a run, as CheckFrameTokens takes them.
using RunTimeCodes = std::vector<std::optional<base::quantity::TimeCode>>;

// A run of several frames needs a frame token in every product's name. The
// case names the product without one, and accepts one frame without tokens.
TEST(CheckFrameTokensTest, NeedsATokenInEveryProductOfSeveralFrames) {
  const std::array<shared::product::PlannedProduct, 2> products = {{
      {.path = "/Render/beauty", .name = "beauty.$F4.exr", .vars = {}},
      {.path = "/Render/depth", .name = "depth.exr", .vars = {}},
  }};
  const RunTimeCodes one = {base::quantity::TimeCode(1)};
  const RunTimeCodes two = {base::quantity::TimeCode(1),
                            base::quantity::TimeCode(2)};

  EXPECT_TRUE(CheckFrameTokens(products, "shot010.usda", one).has_value());
  EXPECT_TRUE(
      CheckFrameTokens(products, "shot010.usda", RunTimeCodes{{}}).has_value());
  const auto checked = CheckFrameTokens(products, "shot010.usda", two);
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(checked.error().message().contains("/Render/depth"));
}

// With a whole step, $F4 gives each frame a file of its own.
TEST(CheckFrameTokensTest, TakesTheWholePartWithAWholeStep) {
  const std::array<shared::product::PlannedProduct, 1> products = {{
      {.path = "/Render/beauty", .name = "beauty.$F4.exr", .vars = {}},
  }};

  EXPECT_TRUE(CheckFrameTokens(products, "shot010.usda",
                               RunTimeCodes{base::quantity::TimeCode(1),
                                            base::quantity::TimeCode(2),
                                            base::quantity::TimeCode(3)})
                  .has_value());
}

// With a step of a half, $F4 gives two frames one file, and the run is refused.
// The error names the product, the two time codes, the file and the token that
// keeps the fraction. With $FF, the same frames pass.
TEST(CheckFrameTokensTest, RefusesTwoFramesOfOneFileName) {
  const std::array<shared::product::PlannedProduct, 2> products = {{
      {.path = "/Render/depth", .name = "depth.$FF.exr", .vars = {}},
      {.path = "/Render/beauty", .name = "beauty.$F4.exr", .vars = {}},
  }};
  const RunTimeCodes halves = {
      base::quantity::TimeCode(0.5), base::quantity::TimeCode(1),
      base::quantity::TimeCode(1.5), base::quantity::TimeCode(2)};

  const auto checked = CheckFrameTokens(products, "shot010.usda", halves);

  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code(), ErrorCode::kInvalidArgument);
  const std::string_view message = checked.error().message();
  EXPECT_TRUE(message.contains("/Render/beauty")) << message;
  EXPECT_TRUE(message.contains("frames 1 and 1.5")) << message;
  EXPECT_TRUE(message.contains("'beauty.0001.exr'")) << message;
  EXPECT_TRUE(message.contains("$FF, which keeps the fraction")) << message;
  EXPECT_TRUE(
      CheckFrameTokens(std::span(products).first(1), "shot010.usda", halves)
          .has_value());
}

// Settings without products write one image, which umbra names after the scene.
// Its name keeps the fraction, so a step of a half passes. The case that is
// refused holds one time code twice, which no name can tell apart.
TEST(CheckFrameTokensTest, ChecksTheImageThatUmbraNames) {
  EXPECT_TRUE(CheckFrameTokens({}, "shots/shot010.usda",
                               RunTimeCodes{base::quantity::TimeCode(1),
                                            base::quantity::TimeCode(1.5)})
                  .has_value());

  const auto checked = CheckFrameTokens(
      {}, "shots/shot010.usda",
      RunTimeCodes{base::quantity::TimeCode(1), base::quantity::TimeCode(1)});

  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(checked.error().message().contains("'shot010.0001.exr'"))
      << checked.error().message();
}

}  // namespace
}  // namespace umbra::coordinator::directory
