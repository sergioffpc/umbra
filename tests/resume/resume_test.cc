// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the check that a resumed run is the run its checkpoint belongs
// to, include/umbra/resume/resume.h. A film whose samples came from two
// versions of a scene is an image of neither, so the check is right when
// the run as it was is accepted, and when each part of the identity that
// changes alone (umbra's version, the commit, the scene, the render
// settings prim, a layer's contents, a layer gone or added, a texture's
// size or time) refuses the resume with an error that names it. Where the
// resumed run starts is right when it is the checkpoint's oldest frame
// among the frames to render, and refused when the frames in progress are
// not among them, one after the other.

#include "umbra/resume/resume.h"

#include <gtest/gtest.h>
#include <sys/stat.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <ios>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "scratch_directory.h"
#include "umbra/core/error.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/resume/checkpoint_file.h"

namespace umbra::resume {
namespace {

using ::umbra::core::ErrorCode;

// The identity of a run of two layers.
CheckpointIdentity RunIdentity() {
  return {
      .umbra = "1.4.0",
      .commit = "8bf805a",
      .scene = "/shots/shot010.usda",
      .settings = "/Render/final",
      .layers =
          {
              {.identifier = "/shots/shot010.usda",
               .sha1 = "da39a3ee5e6b4b0d3255bfef95601890afd80709"},
              {.identifier = "/shots/lights.usda",
               .sha1 = "a9993e364706816aba3e25717850c26c9cd0d89d"},
          },
  };
}

// The size and modification time of the file at `path`, as a checkpoint
// stamps it.
delegate::FileStamp StampOf(const std::filesystem::path& path) {
  struct stat status{};
  EXPECT_EQ(stat(path.c_str(), &status), 0) << path;
  constexpr std::int64_t kNanosecondsPerSecond = 1'000'000'000;
  return {
      .path = path.string(),
      .bytes = static_cast<std::uint64_t>(status.st_size),
      .modified_ns = (static_cast<std::int64_t>(status.st_mtim.tv_sec) *
                      kNanosecondsPerSecond) +
                     static_cast<std::int64_t>(status.st_mtim.tv_nsec),
  };
}

// A checkpoint of the run `identity`, whose frames in progress are
// `frames`, the oldest first, the devices holding `files`.
StoredCheckpoint CheckpointOf(const CheckpointIdentity& identity,
                              const std::vector<std::optional<double>>& frames,
                              const std::vector<delegate::FileStamp>& files) {
  StoredCheckpoint stored{.identity = identity, .frames = {}};
  for (const std::optional<double> frame : frames) {
    stored.frames.push_back({.frame = frame, .products = {}, .files = files});
  }
  return stored;
}

// Expects the resume of `stored` as the run `now` to be refused, naming
// `what`.
void ExpectRefused(const StoredCheckpoint& stored,
                   const CheckpointIdentity& now, std::string_view what) {
  const auto same = CheckSameRun(stored, now);
  ASSERT_FALSE(same.has_value()) << what;
  EXPECT_EQ(same.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(same.error().message().contains(what)) << same.error().message();
}

TEST(CheckSameRunTest, AcceptsTheRunAsItWas) {
  const ScratchDirectory scratch;
  const std::filesystem::path texture = scratch.path() / "wood.exr";
  std::ofstream(texture) << "the texture's texels";
  const StoredCheckpoint stored =
      CheckpointOf(RunIdentity(), {1001.0}, {StampOf(texture)});

  const auto same = CheckSameRun(stored, RunIdentity());

  EXPECT_TRUE(same.has_value()) << same.error().message();
}

TEST(CheckSameRunTest, RefusesAnotherVersionOfUmbra) {
  CheckpointIdentity now = RunIdentity();
  now.umbra = "1.5.0";

  ExpectRefused(CheckpointOf(RunIdentity(), {1001.0}, {}), now,
                "umbra's version changed: the checkpoint's run had 1.4.0, "
                "this one has 1.5.0");
}

TEST(CheckSameRunTest, RefusesAnotherCommit) {
  CheckpointIdentity now = RunIdentity();
  now.commit = "a3d21a9";

  ExpectRefused(CheckpointOf(RunIdentity(), {1001.0}, {}), now,
                "the commit umbra was built from changed");
}

TEST(CheckSameRunTest, RefusesAnotherScene) {
  CheckpointIdentity now = RunIdentity();
  now.scene = "/shots/shot020.usda";

  ExpectRefused(CheckpointOf(RunIdentity(), {1001.0}, {}), now,
                "the scene changed");
}

TEST(CheckSameRunTest, RefusesOtherRenderSettings) {
  CheckpointIdentity now = RunIdentity();
  now.settings = "/Render/preview";

  ExpectRefused(CheckpointOf(RunIdentity(), {1001.0}, {}), now,
                "the render settings changed");
}

TEST(CheckSameRunTest, RefusesALayerWhoseContentsChanged) {
  CheckpointIdentity now = RunIdentity();
  now.layers.at(1).sha1 = "84983e441c3bd26ebaae4aa1f95129e5e54670f1";

  ExpectRefused(CheckpointOf(RunIdentity(), {1001.0}, {}), now,
                "the layer /shots/lights.usda changed");
}

TEST(CheckSameRunTest, RefusesALayerNoLongerInTheStage) {
  CheckpointIdentity now = RunIdentity();
  now.layers.pop_back();

  ExpectRefused(CheckpointOf(RunIdentity(), {1001.0}, {}), now,
                "the layer /shots/lights.usda is no longer in the stage");
}

TEST(CheckSameRunTest, RefusesALayerTheStageDidNotHave) {
  CheckpointIdentity now = RunIdentity();
  now.layers.push_back({.identifier = "/shots/fx.usda", .sha1 = "0"});

  ExpectRefused(CheckpointOf(RunIdentity(), {1001.0}, {}), now,
                "the stage has a layer it did not have: /shots/fx.usda");
}

TEST(CheckSameRunTest, RefusesATextureOfAnotherSize) {
  const ScratchDirectory scratch;
  const std::filesystem::path texture = scratch.path() / "wood.exr";
  std::ofstream(texture) << "the texture's texels";
  const StoredCheckpoint stored =
      CheckpointOf(RunIdentity(), {1001.0}, {StampOf(texture)});
  const auto modified = std::filesystem::last_write_time(texture);
  std::ofstream(texture, std::ios::app) << ", and more";
  // Only the size tells.
  std::filesystem::last_write_time(texture, modified);

  ExpectRefused(stored, RunIdentity(),
                std::format("the texture {} changed", texture.string()));
}

TEST(CheckSameRunTest, RefusesATextureModifiedSince) {
  const ScratchDirectory scratch;
  const std::filesystem::path texture = scratch.path() / "wood.exr";
  std::ofstream(texture) << "the texture's texels";
  const StoredCheckpoint stored =
      CheckpointOf(RunIdentity(), {1001.0}, {StampOf(texture)});
  // Rewritten with as many bytes: only the time tells.
  std::filesystem::last_write_time(
      texture,
      std::filesystem::last_write_time(texture) + std::chrono::seconds(1));

  ExpectRefused(stored, RunIdentity(),
                std::format("the texture {} changed", texture.string()));
}

TEST(CheckSameRunTest, RefusesATextureGoneSince) {
  const ScratchDirectory scratch;
  const std::filesystem::path texture = scratch.path() / "wood.exr";
  std::ofstream(texture) << "the texture's texels";
  const StoredCheckpoint stored =
      CheckpointOf(RunIdentity(), {1001.0}, {StampOf(texture)});
  std::filesystem::remove(texture);

  ExpectRefused(stored, RunIdentity(),
                std::format("the texture {} changed", texture.string()));
}

// The frames 1001 to 1010, one apart, as FirstFrameToRender reads them.
std::optional<double> TenFrames(std::uint64_t index) {
  return 1001.0 + static_cast<double>(index);
}
// The count of TenFrames' frames: any index from it on is past the last.
constexpr std::uint64_t kTenFrames = 10;

TEST(FirstFrameToRenderTest, StartsAtTheOldestFrameInProgress) {
  const auto first = FirstFrameToRender(
      CheckpointOf(RunIdentity(), {1004.0, 1005.0}, {}), kTenFrames, TenFrames);

  ASSERT_TRUE(first.has_value()) << first.error().message();
  EXPECT_EQ(*first, 3U);
}

TEST(FirstFrameToRenderTest, TakesOneFrameInProgressAtTheLastFrame) {
  const auto first = FirstFrameToRender(
      CheckpointOf(RunIdentity(), {1010.0}, {}), kTenFrames, TenFrames);

  ASSERT_TRUE(first.has_value()) << first.error().message();
  EXPECT_EQ(*first, 9U);
}

TEST(FirstFrameToRenderTest, TakesTheDefaultTime) {
  const auto first =
      FirstFrameToRender(CheckpointOf(RunIdentity(), {std::nullopt}, {}), 1,
                         [](std::uint64_t) { return std::optional<double>(); });

  ASSERT_TRUE(first.has_value()) << first.error().message();
  EXPECT_EQ(*first, 0U);
}

TEST(FirstFrameToRenderTest, RefusesAFrameNotAmongTheFramesToRender) {
  // --frames=1001..1010 after a run of 1001..1020 suspended at 1012.
  const auto first = FirstFrameToRender(
      CheckpointOf(RunIdentity(), {1012.0}, {}), kTenFrames, TenFrames);

  ASSERT_FALSE(first.has_value());
  EXPECT_EQ(first.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(
      first.error().message().contains("not among the frames to render"))
      << first.error().message();
}

TEST(FirstFrameToRenderTest, RefusesASecondFrameThatIsNotTheNext) {
  // --step=2 after a run of step 1: 1001, 1003, ...
  const auto first = FirstFrameToRender(
      CheckpointOf(RunIdentity(), {1003.0, 1004.0}, {}), kTenFrames,
      [](std::uint64_t index) {
        return std::optional(1001.0 + (2.0 * static_cast<double>(index)));
      });

  ASSERT_FALSE(first.has_value());
  EXPECT_EQ(first.error().code(), ErrorCode::kInvalidArgument);
}

TEST(FirstFrameToRenderTest, RefusesASecondFrameAfterTheLast) {
  const auto first = FirstFrameToRender(
      CheckpointOf(RunIdentity(), {1010.0, 1011.0}, {}), kTenFrames, TenFrames);

  ASSERT_FALSE(first.has_value());
  EXPECT_EQ(first.error().code(), ErrorCode::kInvalidArgument);
}

}  // namespace
}  // namespace umbra::resume
