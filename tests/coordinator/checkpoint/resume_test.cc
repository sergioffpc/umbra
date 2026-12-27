// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the check that a resumed run is the run of its checkpoint, and of
// the search for the frame where it goes on
// (include/umbra/coordinator/checkpoint/resume.h).
//
// The check. A film with samples from two versions of a scene shows neither. So
// the check must accept the run as it was, and refuse it when any one part of
// its identity changes, even alone. Each test changes one part, and expects an
// error that names that part. The parts are umbra's version, the commit, the
// scene, the render settings prim, a layer's contents, a layer gone or added,
// the color configuration's contents or path, and a texture's size or time. The
// checkpoint holds the commit abbreviated, so one test gives the run the whole
// hash of the same commit.
//
// The search. The resumed run starts at the checkpoint's frame among the frames
// to render. The tests look for a frame in the middle, for the last one, and
// for the default time. They also expect a refusal when the frame is not among
// them.

#include "umbra/coordinator/checkpoint/resume.h"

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
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/checkpoint/checkpoint_file.h"

namespace umbra::coordinator::checkpoint {
namespace {

using ::umbra::base::core::ErrorCode;

// The identity of a run of two layers.
CheckpointIdentity RunIdentity() {
  return {
      .build = {.version = "1.4.0", .commit = "8bf805a"},
      .scene = "/shots/shot010.usda",
      .settings = "/Render/final",
      .kind = contract::metric::DeviceKind::kGpu,
      .layers =
          {
              {.identifier = "/shots/shot010.usda",
               .sha1 = "da39a3ee5e6b4b0d3255bfef95601890afd80709"},
              {.identifier = "/shots/lights.usda",
               .sha1 = "a9993e364706816aba3e25717850c26c9cd0d89d"},
          },
      .color_config = {.source = "/configs/aces.ocio",
                       .sha1 = "84983e441c3bd26ebaae4aa1f95129e5e54670f1"},
  };
}

// The size and modification time of the file at `path`, as a checkpoint
// stamps a file.
FileStamp StampOf(const std::filesystem::path& path) {
  struct stat status{};
  EXPECT_EQ(stat(path.c_str(), &status), 0) << path;
  return {
      .path = path.string(),
      .bytes =
          base::quantity::Bytes(static_cast<std::uint64_t>(status.st_size)),
      .modified = std::chrono::sys_time<std::chrono::nanoseconds>(
          std::chrono::seconds(status.st_mtim.tv_sec) +
          std::chrono::nanoseconds(status.st_mtim.tv_nsec)),
  };
}

// A checkpoint of the run `identity`. Its frame in progress is at
// `time_code`, and the devices hold `files`.
StoredCheckpoint CheckpointOf(const CheckpointIdentity& identity,
                              std::optional<base::quantity::TimeCode> time_code,
                              const std::vector<FileStamp>& files) {
  return {
      .identity = identity,
      .frame = {.time_code = time_code, .products = {}, .files = files},
  };
}

// Expects CheckSameRun to refuse the resume of `stored` as the run `now`.
// The error must name `what`.
void ExpectRefused(const StoredCheckpoint& stored,
                   const CheckpointIdentity& now, std::string_view what) {
  const auto same = CheckSameRun(stored, now);
  ASSERT_FALSE(same.has_value()) << what;
  EXPECT_EQ(same.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(same.error().message().contains(what)) << same.error().message();
}

// The check accepts the run as it was, with its texture untouched.
TEST(CheckSameRunTest, AcceptsTheRunAsItWas) {
  const ScratchDirectory scratch;
  const std::filesystem::path texture = scratch.path() / "wood.exr";
  std::ofstream(texture) << "the texture's texels";
  const StoredCheckpoint stored = CheckpointOf(
      RunIdentity(), {base::quantity::TimeCode(1001.0)}, {StampOf(texture)});

  const auto same = CheckSameRun(stored, RunIdentity());

  EXPECT_TRUE(same.has_value()) << same.error().message();
}

// The check refuses another version of umbra, and says what it was and
// is.
TEST(CheckSameRunTest, RefusesAnotherVersionOfUmbra) {
  CheckpointIdentity now = RunIdentity();
  now.build.version = "1.5.0";

  ExpectRefused(
      CheckpointOf(RunIdentity(), {base::quantity::TimeCode(1001.0)}, {}), now,
      "umbra's version changed: the checkpoint's run had 1.4.0, "
      "this one has 1.5.0");
}

// The checkpoint holds the commit abbreviated, and the run's build holds
// the whole hash. The check accepts the run when the hash starts with the
// checkpoint's 12 digits, and both have the same mark of changes.
TEST(CheckSameRunTest, AcceptsTheWholeHashOfTheCheckpointsCommit) {
  CheckpointIdentity then = RunIdentity();
  then.build.commit = "0123456789ab-dirty";
  CheckpointIdentity now = RunIdentity();
  now.build.commit = "0123456789abcdef0123456789abcdef01234567-dirty";

  const auto same = CheckSameRun(
      CheckpointOf(then, {base::quantity::TimeCode(1001.0)}, {}), now);

  EXPECT_TRUE(same.has_value()) << same.error().message();
}

// A hash that differs within its first 12 digits is another commit. So is
// the same hash without the mark of changes.
TEST(CheckSameRunTest, RefusesAnotherCommitByItsAbbreviation) {
  CheckpointIdentity then = RunIdentity();
  then.build.commit = "0123456789ab-dirty";
  CheckpointIdentity other = RunIdentity();
  other.build.commit = "0123456789a0cdef0123456789abcdef01234567-dirty";
  CheckpointIdentity clean = RunIdentity();
  clean.build.commit = "0123456789abcdef0123456789abcdef01234567";

  ExpectRefused(CheckpointOf(then, {base::quantity::TimeCode(1001.0)}, {}),
                other, "the commit umbra was built from changed");
  ExpectRefused(CheckpointOf(then, {base::quantity::TimeCode(1001.0)}, {}),
                clean, "the commit umbra was built from changed");
}

// The check refuses another commit of the same version.
TEST(CheckSameRunTest, RefusesAnotherCommit) {
  CheckpointIdentity now = RunIdentity();
  now.build.commit = "a3d21a9";

  ExpectRefused(
      CheckpointOf(RunIdentity(), {base::quantity::TimeCode(1001.0)}, {}), now,
      "the commit umbra was built from changed");
}

// The check refuses another scene.
TEST(CheckSameRunTest, RefusesAnotherScene) {
  CheckpointIdentity now = RunIdentity();
  now.scene = "/shots/shot020.usda";

  ExpectRefused(
      CheckpointOf(RunIdentity(), {base::quantity::TimeCode(1001.0)}, {}), now,
      "the scene changed");
}

// The check refuses another render settings prim.
TEST(CheckSameRunTest, RefusesOtherRenderSettings) {
  CheckpointIdentity now = RunIdentity();
  now.settings = "/Render/preview";

  ExpectRefused(
      CheckpointOf(RunIdentity(), {base::quantity::TimeCode(1001.0)}, {}), now,
      "the render settings changed");
}

// The check refuses the other kind of device. The error names both kinds, and
// the option that asks for the checkpoint's.
TEST(CheckSameRunTest, RefusesTheOtherKindOfDevice) {
  CheckpointIdentity now = RunIdentity();
  now.kind = contract::metric::DeviceKind::kCpu;

  ExpectRefused(
      CheckpointOf(RunIdentity(), {base::quantity::TimeCode(1001.0)}, {}), now,
      "the kind of device changed: the checkpoint's run had GPU devices, this "
      "one has CPU devices; resume it with --devices=all,gpu");
  ExpectRefused(CheckpointOf(now, {base::quantity::TimeCode(1001.0)}, {}),
                RunIdentity(), "resume it with --devices=all,cpu");
}

// The check refuses a checkpoint that does not say its kind of device.
TEST(CheckSameRunTest, RefusesACheckpointWithoutAKindOfDevice) {
  CheckpointIdentity then = RunIdentity();
  then.kind = std::nullopt;

  ExpectRefused(CheckpointOf(then, {base::quantity::TimeCode(1001.0)}, {}),
                RunIdentity(),
                "the kind of device changed: the checkpoint's run had none");
}

// The check refuses a layer whose digest changed, and names the layer.
TEST(CheckSameRunTest, RefusesALayerWhoseContentsChanged) {
  CheckpointIdentity now = RunIdentity();
  now.layers.at(1).sha1 = "84983e441c3bd26ebaae4aa1f95129e5e54670f1";

  ExpectRefused(
      CheckpointOf(RunIdentity(), {base::quantity::TimeCode(1001.0)}, {}), now,
      "the layer /shots/lights.usda changed");
}

// The check refuses a stage that lost a layer, and names the layer.
TEST(CheckSameRunTest, RefusesALayerNoLongerInTheStage) {
  CheckpointIdentity now = RunIdentity();
  now.layers.pop_back();

  ExpectRefused(
      CheckpointOf(RunIdentity(), {base::quantity::TimeCode(1001.0)}, {}), now,
      "the layer /shots/lights.usda is no longer in the stage");
}

// The check refuses a stage that gained a layer, and names the layer.
TEST(CheckSameRunTest, RefusesALayerTheStageDidNotHave) {
  CheckpointIdentity now = RunIdentity();
  now.layers.push_back({.identifier = "/shots/fx.usda", .sha1 = "0"});

  ExpectRefused(
      CheckpointOf(RunIdentity(), {base::quantity::TimeCode(1001.0)}, {}), now,
      "the stage has a layer it did not have: /shots/fx.usda");
}

// The check refuses a color configuration of other contents. The error names
// both configurations.
TEST(CheckSameRunTest, RefusesAnotherColorConfiguration) {
  CheckpointIdentity now = RunIdentity();
  now.color_config = {
      .source = "ocio://cg-config-latest",
      .sha1 = "da39a3ee5e6b4b0d3255bfef95601890afd80709",
  };

  ExpectRefused(
      CheckpointOf(RunIdentity(), {base::quantity::TimeCode(1001.0)}, {}), now,
      "the color configuration changed: the checkpoint's run had "
      "/configs/aces.ocio (SHA-1 84983e441c3bd26ebaae4aa1f95129e5e54670f1), "
      "this one has ocio://cg-config-latest "
      "(SHA-1 da39a3ee5e6b4b0d3255bfef95601890afd80709)");
}

// The check refuses a color configuration edited in place: its path is the
// same, and its contents are others.
TEST(CheckSameRunTest, RefusesAColorConfigurationEditedInPlace) {
  CheckpointIdentity now = RunIdentity();
  now.color_config.sha1 = "da39a3ee5e6b4b0d3255bfef95601890afd80709";

  ExpectRefused(
      CheckpointOf(RunIdentity(), {base::quantity::TimeCode(1001.0)}, {}), now,
      "the color configuration changed");
}

// The check refuses the same color configuration at another path. A run resumes
// only as it was started.
TEST(CheckSameRunTest, RefusesTheSameColorConfigurationAtAnotherPath) {
  CheckpointIdentity now = RunIdentity();
  now.color_config.source = "/mnt/configs/aces.ocio";

  ExpectRefused(
      CheckpointOf(RunIdentity(), {base::quantity::TimeCode(1001.0)}, {}), now,
      "the color configuration changed: the checkpoint's run had "
      "/configs/aces.ocio (SHA-1 84983e441c3bd26ebaae4aa1f95129e5e54670f1), "
      "this one has /mnt/configs/aces.ocio "
      "(SHA-1 84983e441c3bd26ebaae4aa1f95129e5e54670f1)");
}

// The check refuses a texture whose size changed. The case keeps the
// modification time, so only the size differs.
TEST(CheckSameRunTest, RefusesATextureOfAnotherSize) {
  const ScratchDirectory scratch;
  const std::filesystem::path texture = scratch.path() / "wood.exr";
  std::ofstream(texture) << "the texture's texels";
  const StoredCheckpoint stored = CheckpointOf(
      RunIdentity(), {base::quantity::TimeCode(1001.0)}, {StampOf(texture)});
  const auto modified = std::filesystem::last_write_time(texture);
  std::ofstream(texture, std::ios::app) << ", and more";
  // The time stays, so only the size tells.
  std::filesystem::last_write_time(texture, modified);

  ExpectRefused(stored, RunIdentity(),
                std::format("the texture {} changed", texture.string()));
}

// The check refuses a texture whose modification time changed. The case
// keeps the size, so only the time differs.
TEST(CheckSameRunTest, RefusesATextureModifiedSince) {
  const ScratchDirectory scratch;
  const std::filesystem::path texture = scratch.path() / "wood.exr";
  std::ofstream(texture) << "the texture's texels";
  const StoredCheckpoint stored = CheckpointOf(
      RunIdentity(), {base::quantity::TimeCode(1001.0)}, {StampOf(texture)});
  // The file keeps its bytes, so only the time tells.
  std::filesystem::last_write_time(
      texture,
      std::filesystem::last_write_time(texture) + std::chrono::seconds(1));

  ExpectRefused(stored, RunIdentity(),
                std::format("the texture {} changed", texture.string()));
}

// The check refuses a texture that is gone from the disk.
TEST(CheckSameRunTest, RefusesATextureGoneSince) {
  const ScratchDirectory scratch;
  const std::filesystem::path texture = scratch.path() / "wood.exr";
  std::ofstream(texture) << "the texture's texels";
  const StoredCheckpoint stored = CheckpointOf(
      RunIdentity(), {base::quantity::TimeCode(1001.0)}, {StampOf(texture)});
  std::filesystem::remove(texture);

  ExpectRefused(stored, RunIdentity(),
                std::format("the texture {} changed", texture.string()));
}

// The time codes of the frames 1001 to 1010, one apart, as
// FirstFrameToRender reads them.
std::optional<base::quantity::TimeCode> TenFrames(
    base::quantity::FrameIndex index) {
  return base::quantity::TimeCode(1001.0 + static_cast<double>(index.Value()));
}
// The count of TenFrames' frames. Any index from this count on is past the
// last frame.
constexpr base::quantity::FrameCount kTenFrames(10);

// The resumed run starts at the index of the frame in progress: 1004 is
// index 3 of 1001 to 1010.
TEST(FirstFrameToRenderTest, StartsAtTheFrameInProgress) {
  const auto first = FirstFrameToRender(
      CheckpointOf(RunIdentity(), {base::quantity::TimeCode(1004.0)}, {}),
      kTenFrames, TenFrames);

  ASSERT_TRUE(first.has_value()) << first.error().message();
  EXPECT_EQ(*first, base::quantity::FrameIndex(3));
}

// The search reaches the last frame: 1010 is index 9.
TEST(FirstFrameToRenderTest, TakesTheLastFrame) {
  const auto first = FirstFrameToRender(
      CheckpointOf(RunIdentity(), {base::quantity::TimeCode(1010.0)}, {}),
      kTenFrames, TenFrames);

  ASSERT_TRUE(first.has_value()) << first.error().message();
  EXPECT_EQ(*first, base::quantity::FrameIndex(9));
}

// A run of the default time alone starts at its one frame, index 0.
TEST(FirstFrameToRenderTest, TakesTheDefaultTime) {
  const auto first = FirstFrameToRender(
      CheckpointOf(RunIdentity(), {std::nullopt}, {}),
      base::quantity::FrameCount(1), [](base::quantity::FrameIndex) {
        return std::optional<base::quantity::TimeCode>();
      });

  ASSERT_TRUE(first.has_value()) << first.error().message();
  EXPECT_EQ(*first, base::quantity::FrameIndex(0));
}

// The search refuses a frame in progress outside the frames to render,
// after --frames changed.
TEST(FirstFrameToRenderTest, RefusesAFrameNotAmongTheFramesToRender) {
  // The run of 1001..1020 suspended at 1012, and resumes with
  // --frames=1001..1010.
  const auto first = FirstFrameToRender(
      CheckpointOf(RunIdentity(), {base::quantity::TimeCode(1012.0)}, {}),
      kTenFrames, TenFrames);

  ASSERT_FALSE(first.has_value());
  EXPECT_EQ(first.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(
      first.error().message().contains("not among the frames to render"))
      << first.error().message();
}

// The search refuses a frame in progress that a new step skips.
TEST(FirstFrameToRenderTest, RefusesAFrameAStepChangedSkips) {
  // The run of step 1 suspended at 1004, and resumes with --step=2. The
  // frames are 1001, 1003, 1005 and so on.
  const auto first = FirstFrameToRender(
      CheckpointOf(RunIdentity(), {base::quantity::TimeCode(1004.0)}, {}),
      kTenFrames, [](base::quantity::FrameIndex index) {
        return std::optional(base::quantity::TimeCode(
            1001.0 + (2.0 * static_cast<double>(index.Value()))));
      });

  ASSERT_FALSE(first.has_value());
  EXPECT_EQ(first.error().code(), ErrorCode::kInvalidArgument);
}

}  // namespace
}  // namespace umbra::coordinator::checkpoint
