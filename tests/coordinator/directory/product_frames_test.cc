// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the frames of a product in the run directories
// (include/umbra/coordinator/directory/product_frames.h). Each test makes a
// settings' directory with run directories and empty files in them, since the
// search reads only names. The module is right when:
// - a productName splits into the directory that all its frames share, and
//   the pattern of their paths below it;
// - the frames of a product are the files that its productName names, for any
//   frame, in every run directory. Other files are left out;
// - a frame token may stand in a directory's name, and $FF also matches a
//   fraction;
// - a product of the settings is searched for only when its productName has a
//   frame token, and the implicit product is named after the scene;
// - a frame whose run holds its checkpoint is counted as not finished, and a
//   checkpoint of a frame outside the run's name counts for none;
// - a product without a frame is refused, and so are a frame that two run
//   directories hold, and a run directory that lacks a frame that its name
//   gives. Each error names what the user has to look at;
// - the frames to denoise are found with or without a frame token, in the
//   run of the default time too, and a movie leaves out the file of the
//   default time. A frame that a run lacks is counted by its
//   time code, and a frame that two run directories hold is refused.

#include "umbra/coordinator/directory/product_frames.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "../checkpoint/scratch_directory.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/directory/run_directory.h"

namespace umbra::coordinator::directory {
namespace {

using ::umbra::base::core::ErrorCode;
using ::umbra::base::quantity::TimeCode;
using ::umbra::base::quantity::TimeCodeInterval;

// Makes the empty file `file`, and the directories that lead to it.
void Touch(const std::filesystem::path& file) {
  std::filesystem::create_directories(file.parent_path());
  const std::ofstream made(file);
  ASSERT_TRUE(made.good()) << file;
}

// The run of the frames `first` to `last`, one apart, in the directory named
// after them below `settings`. The directory is made, and holds no checkpoint.
FoundRun RunOf(const std::filesystem::path& settings, double first,
               double last) {
  const RunFrames frames{
      .first = TimeCode(first),
      .last = TimeCode(last),
      .step = TimeCodeInterval(1.0),
  };
  const std::filesystem::path directory = settings / FramesName(frames);
  std::filesystem::create_directories(directory);
  return {.frames = frames, .directory = directory, .checkpoints = {}};
}

// The product of the settings whose productName is `pattern`.
FramedProduct ProductOf(std::string_view pattern) {
  return {
      .name = "/Render/beauty",
      .pattern = std::string(pattern),
      .scene = std::nullopt,
  };
}

// The paths of `frames` below `settings`, with '/' between their parts.
std::vector<std::string> Below(const std::filesystem::path& settings,
                               const std::vector<std::string>& frames) {
  std::vector<std::string> below;
  for (const std::string& frame : frames) {
    below.push_back(std::filesystem::path(frame)
                        .lexically_relative(settings)
                        .generic_string());
  }
  return below;
}

// A productName without a directory has its frames in the run directory
// itself. One with directories before its first token has them below those,
// and the rest is the pattern. Directories after the token stay in the pattern.
TEST(ProductFramesTest, SplitsAProductNameIntoADirectoryAndAPattern) {
  const FrameFiles plain = FrameFilesOf("beauty.$F4.exr", "final/1-24");
  const FrameFiles below = FrameFilesOf("color/a/beauty.$F4.exr", "final/1-24");
  const FrameFiles token = FrameFilesOf("color/$F4/beauty.exr", "final/1-24");

  EXPECT_EQ(plain.directory, std::filesystem::path("final/1-24"));
  EXPECT_EQ(plain.pattern, "beauty.$F4.exr");
  EXPECT_EQ(below.directory, std::filesystem::path("final/1-24/color/a"));
  EXPECT_EQ(below.pattern, "beauty.$F4.exr");
  EXPECT_EQ(token.directory, std::filesystem::path("final/1-24/color"));
  EXPECT_EQ(token.pattern, "$F4/beauty.exr");
}

// Each of the three frame tokens leaves a name, and the text around it stays.
TEST(ProductFramesTest, TakesTheFrameTokensOutOfAName) {
  EXPECT_EQ(WithoutFrameTokens("beauty.$F4"), "beauty.");
  EXPECT_EQ(WithoutFrameTokens("$F_beauty_$FF.v2"), "_beauty_.v2");
  EXPECT_EQ(WithoutFrameTokens("$F4"), "");
  EXPECT_EQ(WithoutFrameTokens("beauty"), "beauty");
}

// Two runs hold frames 1 to 2 and 3 to 4. The product's frames are the four
// files that its productName names. A file of another product, one with a
// wrong extension and one without a number are left out.
TEST(ProductFramesTest, FindsTheFramesOfAProductInEveryRun) {
  const checkpoint::ScratchDirectory scratch;
  const std::vector<FoundRun> runs = {RunOf(scratch.path(), 1.0, 2.0),
                                      RunOf(scratch.path(), 3.0, 4.0)};
  for (const std::string_view file :
       {"1-2/beauty.0001.exr", "1-2/beauty.0002.exr", "3-4/beauty.0003.exr",
        "3-4/beauty.0004.exr", "1-2/depth.0001.exr", "1-2/beauty.0001.png",
        "3-4/beauty.exr", "3-4/beauty.000x.exr"}) {
    Touch(scratch.path() / file);
  }

  const auto found =
      FindProductFrames(ProductOf("beauty.$F4.exr"), scratch.path(), runs);

  ASSERT_TRUE(found.has_value()) << found.error().message();
  EXPECT_EQ(
      Below(scratch.path(), found->frames),
      (std::vector<std::string>{"1-2/beauty.0001.exr", "1-2/beauty.0002.exr",
                                "3-4/beauty.0003.exr", "3-4/beauty.0004.exr"}));
  EXPECT_EQ(found->directories,
            (std::vector<std::filesystem::path>{scratch.path() / "1-2",
                                                scratch.path() / "3-4"}));
}

// The frames come in the order of their names as text: frame 10 before frame
// 9, when the token has no zeros in front.
TEST(ProductFramesTest, GivesTheFramesInTheOrderOfTheirNames) {
  const checkpoint::ScratchDirectory scratch;
  const std::vector<FoundRun> runs = {RunOf(scratch.path(), 9.0, 10.0)};
  Touch(scratch.path() / "9-10/beauty.9.exr");
  Touch(scratch.path() / "9-10/beauty.10.exr");

  const auto found =
      FindProductFrames(ProductOf("beauty.$F.exr"), scratch.path(), runs);

  ASSERT_TRUE(found.has_value()) << found.error().message();
  EXPECT_EQ(
      Below(scratch.path(), found->frames),
      (std::vector<std::string>{"9-10/beauty.10.exr", "9-10/beauty.9.exr"}));
}

// Directories before the token lead to the frames in each run, and are the
// directory that the result names.
TEST(ProductFramesTest, FindsFramesBelowTheDirectoriesOfTheProductName) {
  const checkpoint::ScratchDirectory scratch;
  const std::vector<FoundRun> runs = {RunOf(scratch.path(), 1.0, 2.0)};
  Touch(scratch.path() / "1-2/color/beauty.0001.exr");
  Touch(scratch.path() / "1-2/color/beauty.0002.exr");
  Touch(scratch.path() / "1-2/beauty.0001.exr");

  const auto found = FindProductFrames(ProductOf("color/beauty.$F4.exr"),
                                       scratch.path(), runs);

  ASSERT_TRUE(found.has_value()) << found.error().message();
  EXPECT_EQ(Below(scratch.path(), found->frames),
            (std::vector<std::string>{"1-2/color/beauty.0001.exr",
                                      "1-2/color/beauty.0002.exr"}));
  EXPECT_EQ(
      found->directories,
      (std::vector<std::filesystem::path>{scratch.path() / "1-2" / "color"}));
}

// A token in a directory's name gives each frame a directory of its own.
TEST(ProductFramesTest, FindsFramesWhoseDirectoryHoldsTheToken) {
  const checkpoint::ScratchDirectory scratch;
  const std::vector<FoundRun> runs = {RunOf(scratch.path(), 1.0, 2.0)};
  Touch(scratch.path() / "1-2/0001/beauty.exr");
  Touch(scratch.path() / "1-2/0002/beauty.exr");
  Touch(scratch.path() / "1-2/other/beauty.exr");

  const auto found =
      FindProductFrames(ProductOf("$F4/beauty.exr"), scratch.path(), runs);

  ASSERT_TRUE(found.has_value()) << found.error().message();
  EXPECT_EQ(
      Below(scratch.path(), found->frames),
      (std::vector<std::string>{"1-2/0001/beauty.exr", "1-2/0002/beauty.exr"}));
}

// $FF matches a time code with a fraction, and one with a minus sign. $F4
// matches the whole part alone, so it refuses the fraction.
TEST(ProductFramesTest, MatchesAFractionOnlyWithTheTokenThatWritesOne) {
  const checkpoint::ScratchDirectory scratch;
  const std::vector<FoundRun> runs = {{.frames = std::nullopt,
                                       .directory = scratch.path() / "run",
                                       .checkpoints = {}}};
  Touch(scratch.path() / "run/beauty.12.5.exr");
  Touch(scratch.path() / "run/beauty.-3.exr");

  const auto fraction =
      FindProductFrames(ProductOf("beauty.$FF.exr"), scratch.path(), runs);
  const auto whole =
      FindProductFrames(ProductOf("beauty.$F4.exr"), scratch.path(), runs);

  ASSERT_TRUE(fraction.has_value()) << fraction.error().message();
  EXPECT_EQ(
      Below(scratch.path(), fraction->frames),
      (std::vector<std::string>{"run/beauty.-3.exr", "run/beauty.12.5.exr"}));
  ASSERT_TRUE(whole.has_value()) << whole.error().message();
  EXPECT_EQ(Below(scratch.path(), whole->frames),
            (std::vector<std::string>{"run/beauty.-3.exr"}));
}

// The implicit product's files are named after the scene, with the frame's
// number of four characters: "shot010.0001.exr".
TEST(ProductFramesTest, FindsTheFramesOfTheImplicitProduct) {
  const checkpoint::ScratchDirectory scratch;
  const std::vector<FoundRun> runs = {RunOf(scratch.path(), 1.0, 2.0)};
  Touch(scratch.path() / "1-2/shot010.0001.exr");
  Touch(scratch.path() / "1-2/shot010.0002.exr");
  const FramedProduct implicit{
      .name = "the implicit product",
      .pattern = "shot010.$FF.exr",
      .scene = "scenes/shot010.usda",
  };

  const auto found = FindProductFrames(implicit, scratch.path(), runs);

  ASSERT_TRUE(found.has_value()) << found.error().message();
  EXPECT_EQ(Below(scratch.path(), found->frames),
            (std::vector<std::string>{"1-2/shot010.0001.exr",
                                      "1-2/shot010.0002.exr"}));
}

// A movie takes the numbered frames alone. The file of the default time,
// "shot010.exr" in the run of the default time, which a denoise finds, is no
// frame of the movie.
TEST(ProductFramesTest, AMovieLeavesOutTheFileOfTheDefaultTime) {
  const checkpoint::ScratchDirectory scratch;
  const std::vector<FoundRun> runs = {{.frames = std::nullopt,
                                       .directory = scratch.path() / "default",
                                       .checkpoints = {}},
                                      RunOf(scratch.path(), 1.0, 2.0)};
  Touch(scratch.path() / "default/shot010.exr");
  Touch(scratch.path() / "1-2/shot010.0001.exr");
  Touch(scratch.path() / "1-2/shot010.0002.exr");

  const auto found = FindProductFrames(
      ImplicitFramedProduct("scenes/shot010.usda"), scratch.path(), runs);

  ASSERT_TRUE(found.has_value()) << found.error().message();
  EXPECT_EQ(Below(scratch.path(), found->frames),
            (std::vector<std::string>{"1-2/shot010.0001.exr",
                                      "1-2/shot010.0002.exr"}));
}

// The implicit product's file has the frame's number, and not the token's
// expansion. So a run that lacks frame 2 is told of "shot010.0002.exr".
TEST(ProductFramesTest, NamesTheMissingFrameOfTheImplicitProduct) {
  const checkpoint::ScratchDirectory scratch;
  const std::vector<FoundRun> runs = {RunOf(scratch.path(), 1.0, 2.0)};
  Touch(scratch.path() / "1-2/shot010.0001.exr");

  const auto found = FindProductFrames(
      ImplicitFramedProduct("scenes/shot010.usda"), scratch.path(), runs);

  ASSERT_FALSE(found.has_value());
  EXPECT_TRUE(std::string(found.error().message())
                  .contains("lacks frame 2 of the implicit product, "
                            "'shot010.0002.exr'"))
      << found.error().message();
}

// A product of the settings is searched for under its prim's path, by its
// productName without a directory that it enters and leaves again. One without
// a frame token has one image, and is not searched for.
TEST(ProductFramesTest, AProductIsFramedOnlyWithAFrameToken) {
  const auto framed = FramedProductOf({
      .path = "/Render/beauty",
      .name = "color/../beauty.$F4.exr",
      .vars = {},
  });
  const auto still = FramedProductOf({
      .path = "/Render/still",
      .name = "still.exr",
      .vars = {},
  });

  ASSERT_TRUE(framed.has_value());
  EXPECT_EQ(framed->name, "/Render/beauty");
  EXPECT_EQ(framed->pattern, "beauty.$F4.exr");
  EXPECT_EQ(framed->scene, std::nullopt);
  EXPECT_EQ(still, std::nullopt);
}

// The implicit product is named after the scene's file, without its directory
// and its extension, and its token matches a frame with a fraction.
TEST(ProductFramesTest, TheImplicitProductIsNamedAfterTheScene) {
  const FramedProduct implicit = ImplicitFramedProduct("scenes/shot010.usda");

  EXPECT_EQ(implicit.name, "the implicit product");
  EXPECT_EQ(implicit.pattern, "shot010.$FF.exr");
  EXPECT_EQ(implicit.scene, "scenes/shot010.usda");
}

// A run whose directory is not there holds no frame, and is no error by
// itself: here it is the run of the default time, whose name gives no frame.
TEST(ProductFramesTest, ARunWithoutItsDirectoryHoldsNoFrame) {
  const checkpoint::ScratchDirectory scratch;
  const std::vector<FoundRun> runs = {{.frames = std::nullopt,
                                       .directory = scratch.path() / "missing",
                                       .checkpoints = {}},
                                      RunOf(scratch.path(), 1.0, 1.0)};
  Touch(scratch.path() / "1-1/beauty.0001.exr");

  const auto found =
      FindProductFrames(ProductOf("beauty.$F4.exr"), scratch.path(), runs);

  ASSERT_TRUE(found.has_value()) << found.error().message();
  EXPECT_EQ(Below(scratch.path(), found->frames),
            (std::vector<std::string>{"1-1/beauty.0001.exr"}));
  EXPECT_EQ(found->directories,
            (std::vector<std::filesystem::path>{scratch.path() / "1-1"}));
}

// A directory whose name gives more frames than umbra counts is refused, and
// the error names the directory.
TEST(ProductFramesTest, RefusesARunWhoseNameGivesTooManyFrames) {
  const checkpoint::ScratchDirectory scratch;
  const FoundRun run{
      .frames = RunFrames{.first = TimeCode(0.0),
                          .last = TimeCode(1e17),
                          .step = TimeCodeInterval(1.0)},
      .directory = scratch.path() / "huge",
      .checkpoints = {},
  };
  Touch(scratch.path() / "huge/beauty.0000.exr");

  const auto found =
      FindProductFrames(ProductOf("beauty.$F4.exr"), scratch.path(), {&run, 1});

  ASSERT_FALSE(found.has_value());
  EXPECT_EQ(found.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(
      std::string(found.error().message())
          .starts_with("encode: '" + run.directory.string() + "' names "))
      << found.error().message();
}

// A product without a single file was renamed since the render, or never
// rendered. The error names the product, the name searched for, and the first
// frame and its run directory.
TEST(ProductFramesTest, RefusesAProductWithoutAFrame) {
  const checkpoint::ScratchDirectory scratch;
  const std::vector<FoundRun> runs = {RunOf(scratch.path(), 1.0, 2.0)};
  Touch(scratch.path() / "1-2/depth.0001.exr");

  const auto found =
      FindProductFrames(ProductOf("beauty.$F4.exr"), scratch.path(), runs);

  ASSERT_FALSE(found.has_value());
  EXPECT_EQ(found.error().code(), ErrorCode::kInvalidArgument);
  const std::string message(found.error().message());
  EXPECT_TRUE(message.starts_with(
      "encode: /Render/beauty has no frames in the run directories of '" +
      scratch.path().string() +
      "': no file is named 'beauty.$F4.exr' for any frame, from frame 1 in '" +
      (scratch.path() / "1-2").string() + "' on."))
      << message;
}

// Runs of frames 1 to 2 and 2 to 3 both hold frame 2. umbra does not choose
// one, and names the frame and both directories.
TEST(ProductFramesTest, RefusesAFrameThatTwoRunsHold) {
  const checkpoint::ScratchDirectory scratch;
  const std::vector<FoundRun> runs = {RunOf(scratch.path(), 1.0, 2.0),
                                      RunOf(scratch.path(), 2.0, 3.0)};
  for (const std::string_view file :
       {"1-2/beauty.0001.exr", "1-2/beauty.0002.exr", "2-3/beauty.0002.exr",
        "2-3/beauty.0003.exr"}) {
    Touch(scratch.path() / file);
  }

  const auto found =
      FindProductFrames(ProductOf("beauty.$F4.exr"), scratch.path(), runs);

  ASSERT_FALSE(found.has_value());
  EXPECT_EQ(found.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_EQ(found.error().message(),
            "encode: /Render/beauty has frames in two run directories, so the "
            "movie would take one of them at random: 'beauty.0002.exr' in '" +
                (scratch.path() / "1-2").string() + "' and '" +
                (scratch.path() / "2-3").string() +
                "'. Delete the run directory whose frames do not belong in "
                "the movie");
}

// The directory 1-3 holds frames 1 and 2 alone. Its run ended too soon, so
// the error names the directory, the first frame that it lacks and its file,
// and says to remove the directory to render again.
TEST(ProductFramesTest, RefusesARunThatLacksAFrameOfItsName) {
  const checkpoint::ScratchDirectory scratch;
  const std::vector<FoundRun> runs = {RunOf(scratch.path(), 1.0, 3.0)};
  Touch(scratch.path() / "1-3/beauty.0001.exr");
  Touch(scratch.path() / "1-3/beauty.0002.exr");

  const auto found =
      FindProductFrames(ProductOf("beauty.$F4.exr"), scratch.path(), runs);

  ASSERT_FALSE(found.has_value());
  EXPECT_EQ(found.error().code(), ErrorCode::kInvalidArgument);
  const std::string message(found.error().message());
  const std::string directory = (scratch.path() / "1-3").string();
  EXPECT_TRUE(message.starts_with("encode: the run in '" + directory +
                                  "' lacks frame 3 of /Render/beauty, "
                                  "'beauty.0003.exr'. The run may have been "
                                  "killed or cancelled"))
      << message;
  EXPECT_TRUE(message.ends_with("If it ended too soon, remove '" + directory +
                                "' to render again"))
      << message;
}

// A run with a checkpoint goes on from it, so the advice is to run its render
// command again, and not to remove the directory.
TEST(ProductFramesTest, SaysToResumeARunThatHoldsACheckpoint) {
  const checkpoint::ScratchDirectory scratch;
  FoundRun run = RunOf(scratch.path(), 1.0, 2.0);
  run.checkpoints = {run.directory / "checkpoint.0002"};
  Touch(scratch.path() / "1-2/beauty.0001.exr");

  const auto found =
      FindProductFrames(ProductOf("beauty.$F4.exr"), scratch.path(), {&run, 1});

  ASSERT_FALSE(found.has_value());
  const std::string message(found.error().message());
  EXPECT_TRUE(message.ends_with(
      "lacks frame 2 of /Render/beauty, 'beauty.0002.exr'. The run has a "
      "checkpoint: running its render command again goes on with it"))
      << message;
}

// A frame is not finished when its run holds its checkpoint. Of runs 1-2 and
// 3-4, frame 2 has its checkpoint. The checkpoint of frame 7, which no run's
// name gives, counts for no frame of the product.
TEST(ProductFramesTest, CountsTheFramesWhoseRunHoldsTheirCheckpoint) {
  const checkpoint::ScratchDirectory scratch;
  std::vector<FoundRun> runs = {RunOf(scratch.path(), 1.0, 2.0),
                                RunOf(scratch.path(), 3.0, 4.0)};
  runs.front().checkpoints = {runs.front().directory / "checkpoint.0002",
                              runs.front().directory / "checkpoint.0007"};
  for (const std::string_view file :
       {"1-2/beauty.0001.exr", "1-2/beauty.0002.exr", "3-4/beauty.0003.exr",
        "3-4/beauty.0004.exr"}) {
    Touch(scratch.path() / file);
  }

  const auto found =
      FindProductFrames(ProductOf("beauty.$F4.exr"), scratch.path(), runs);

  ASSERT_TRUE(found.has_value()) << found.error().message();
  EXPECT_EQ(found->unfinished, base::quantity::FrameCount(1));
}

// A run without a checkpoint has every frame finished.
TEST(ProductFramesTest, CountsNoUnfinishedFrameWithoutACheckpoint) {
  const checkpoint::ScratchDirectory scratch;
  const std::vector<FoundRun> runs = {RunOf(scratch.path(), 1.0, 2.0)};
  Touch(scratch.path() / "1-2/beauty.0001.exr");
  Touch(scratch.path() / "1-2/beauty.0002.exr");

  const auto found =
      FindProductFrames(ProductOf("beauty.$F4.exr"), scratch.path(), runs);

  ASSERT_TRUE(found.has_value()) << found.error().message();
  EXPECT_EQ(found->unfinished, base::quantity::FrameCount());
}

// A frame of the right name in the wrong run does not stand for the frame
// that a run lacks: 1-2 lacks frame 2, though 3-4 holds a file of that name.
TEST(ProductFramesTest, AFrameCountsOnlyInTheRunThatRendersIt) {
  const checkpoint::ScratchDirectory scratch;
  const std::vector<FoundRun> runs = {RunOf(scratch.path(), 1.0, 2.0),
                                      RunOf(scratch.path(), 3.0, 4.0)};
  for (const std::string_view file :
       {"1-2/beauty.0001.exr", "3-4/beauty.0002.exr", "3-4/beauty.0003.exr",
        "3-4/beauty.0004.exr"}) {
    Touch(scratch.path() / file);
  }

  const auto found =
      FindProductFrames(ProductOf("beauty.$F4.exr"), scratch.path(), runs);

  ASSERT_FALSE(found.has_value());
  EXPECT_TRUE(std::string(found.error().message())
                  .starts_with("encode: the run in '" +
                               (scratch.path() / "1-2").string() +
                               "' lacks frame 2 of /Render/beauty"))
      << found.error().message();
}

// The paths of the frames to denoise `found` below `settings`.
std::vector<std::string> BelowToDenoise(const std::filesystem::path& settings,
                                        const FramesToDenoise& found) {
  std::vector<std::string> below;
  for (const FrameToDenoise& frame : found.frames) {
    below.push_back(frame.file.lexically_relative(settings).generic_string());
  }
  return below;
}

// A denoise counts the frames that a run lacks, by their time codes, and is
// no error: 1-3 lacks frame 2, and 4-5 holds no frame at all. Each frame found
// knows the run that holds it.
TEST(ProductFramesTest, ADenoiseCountsTheFramesThatARunLacks) {
  const checkpoint::ScratchDirectory scratch;
  const std::vector<FoundRun> runs = {RunOf(scratch.path(), 1.0, 3.0),
                                      RunOf(scratch.path(), 4.0, 5.0)};
  Touch(scratch.path() / "1-3/beauty.0001.exr");
  Touch(scratch.path() / "1-3/beauty.0003.exr");

  const auto found =
      FindFramesToDenoise(ProductOf("beauty.$F4.exr"), scratch.path(), runs);

  ASSERT_TRUE(found.has_value()) << found.error().message();
  EXPECT_EQ(
      BelowToDenoise(scratch.path(), *found),
      (std::vector<std::string>{"1-3/beauty.0001.exr", "1-3/beauty.0003.exr"}));
  EXPECT_EQ(found->frames.front().run, scratch.path() / "1-3");
  EXPECT_EQ(found->missing, (std::vector<std::optional<TimeCode>>{
                                TimeCode(2.0), TimeCode(4.0), TimeCode(5.0)}));
}

// A product without a frame token, searched for as SearchedProductOf gives
// it, has one frame in each run of one frame, and in the run of the default
// time. The implicit product's still there is "<scene>.exr".
TEST(ProductFramesTest, ADenoiseFindsStillsInEveryRun) {
  const checkpoint::ScratchDirectory scratch;
  const std::vector<FoundRun> runs = {{.frames = std::nullopt,
                                       .directory = scratch.path() / "default",
                                       .checkpoints = {}},
                                      RunOf(scratch.path(), 1.0, 1.0)};
  Touch(scratch.path() / "default/still.exr");
  Touch(scratch.path() / "1-1/still.exr");
  Touch(scratch.path() / "default/shot010.exr");
  const FramedProduct still = SearchedProductOf({
      .path = "/Render/still",
      .name = "./still.exr",
      .vars = {},
  });

  const auto stills = FindFramesToDenoise(still, scratch.path(), runs);
  const auto implicit = FindFramesToDenoise(
      ImplicitFramedProduct("scenes/shot010.usda"), scratch.path(), runs);

  EXPECT_EQ(still.pattern, "still.exr");
  ASSERT_TRUE(stills.has_value()) << stills.error().message();
  EXPECT_EQ(BelowToDenoise(scratch.path(), *stills),
            (std::vector<std::string>{"1-1/still.exr", "default/still.exr"}));
  EXPECT_TRUE(stills->missing.empty());
  ASSERT_TRUE(implicit.has_value()) << implicit.error().message();
  EXPECT_EQ(BelowToDenoise(scratch.path(), *implicit),
            (std::vector<std::string>{"default/shot010.exr"}));
  EXPECT_EQ(implicit->missing,
            (std::vector<std::optional<TimeCode>>{TimeCode(1.0)}));
}

// A denoise refuses a frame that two run directories hold, as a movie does,
// in its own words.
TEST(ProductFramesTest, ADenoiseRefusesAFrameThatTwoRunsHold) {
  const checkpoint::ScratchDirectory scratch;
  const std::vector<FoundRun> runs = {RunOf(scratch.path(), 1.0, 2.0),
                                      RunOf(scratch.path(), 2.0, 3.0)};
  Touch(scratch.path() / "1-2/beauty.0002.exr");
  Touch(scratch.path() / "2-3/beauty.0002.exr");

  const auto found =
      FindFramesToDenoise(ProductOf("beauty.$F4.exr"), scratch.path(), runs);

  ASSERT_FALSE(found.has_value());
  EXPECT_EQ(found.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(std::string(found.error().message())
                  .starts_with("denoise: /Render/beauty has frames in two run "
                               "directories, so the denoise would take one of "
                               "them at random: 'beauty.0002.exr'"))
      << found.error().message();
}

}  // namespace
}  // namespace umbra::coordinator::directory
