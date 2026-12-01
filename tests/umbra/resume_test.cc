// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the check that a resume continues the run its checkpoint belongs
// to (apps/umbra/resume.h, CheckSameRun): a film whose samples came from two
// versions of a scene is an image of neither, with nothing in it to say so,
// so a resume of a run that changed since its checkpoint is refused, and the
// refusal names what changed, what it was and what it is. A run that did not
// change is accepted, as read back from its checkpoint's file too, so that
// what the file keeps of the run compares equal to the run itself.
//
// Each kind of change is checked on its own against one unchanged run: umbra's
// version and commit, the scene, the render settings, a layer's digest, a
// layer gone or added, and a texture's size or modification time, which are
// read again from the disk. The texture is a file of the test whose size and
// modification time it sets, so the expected stamps are known literals.
//
// The scene is one file however the command names it, as its identity
// gives it (CanonicalScenePath): from the working directory, by its absolute
// path or through a symlinked directory, each is accepted. A file of the
// same name in another directory, whose run directory is the same, is
// another scene and is refused.

#include "resume.h"

#include <OpenImageIO/imageio.h>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/stat.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <expected>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "checkpoint.h"
#include "umbra/core/error.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/device/device.h"
#include "umbra/ext/oiio/oiio.h"

namespace umbra::umbra {
namespace {

// The texture's modification time, in seconds and nanoseconds since the
// epoch, as the test sets it: 2023-11-14 22:13:20.000000123 UTC.
constexpr std::time_t kModifiedSeconds = 1'700'000'000;
constexpr decltype(timespec::tv_nsec) kModifiedNanoseconds = 123;
// The same time in nanoseconds since the epoch, as a checkpoint stamps it.
constexpr std::int64_t kModifiedNs =
    (std::int64_t{kModifiedSeconds} * 1'000'000'000) + kModifiedNanoseconds;
// The texture's contents; its size is their 8 bytes.
constexpr std::string_view kTexture = "texture!";

// A directory of its own in the test's temporary directory, removed with it,
// holding a texture of a known size and modification time.
class ResumeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    directory_ =
        std::filesystem::path(::testing::TempDir()) /
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    std::filesystem::create_directories(directory_);
    // A space in its name, as a path in a checkpoint's header may have.
    texture_ = (directory_ / "wood albedo.png").string();
    std::ofstream(directory_ / "scene.usda") << "#usda 1.0\n";
    ASSERT_NO_FATAL_FAILURE(
        WriteTexture(kTexture, kModifiedSeconds, kModifiedNanoseconds));
  }
  void TearDown() override { std::filesystem::remove_all(directory_); }

  // Replaces the texture with `contents`, modified at `seconds` and
  // `nanoseconds` since the epoch.
  void WriteTexture(std::string_view contents, std::time_t seconds,
                    decltype(timespec::tv_nsec) nanoseconds) const {
    std::ofstream(texture_, std::ios::binary | std::ios::trunc) << contents;
    const std::array<timespec, 2> times{
        {{.tv_sec = seconds, .tv_nsec = nanoseconds},
         {.tv_sec = seconds, .tv_nsec = nanoseconds}},
    };
    // POSIX's (fcntl.h, sys/stat.h): std::filesystem sets a modification
    // time only in its own clock, whose epoch is the implementation's.
    ASSERT_EQ(utimensat(AT_FDCWD, texture_.c_str(), times.data(), 0), 0);
  }

  // The run as its checkpoint stores it: what the command and the stage
  // gave when it was written, and the texture its devices held, as it was.
  [[nodiscard]] StoredCheckpoint Stored() const {
    StoredCheckpoint stored;
    stored.identity = Identity();
    stored.frame.files = {
        {
            .path = texture_,
            .bytes = kTexture.size(),
            .modified_ns = kModifiedNs,
        },
    };
    return stored;
  }

  // Where a test writes the checkpoint it reads back, in its directory.
  [[nodiscard]] std::string CheckpointPath() const {
    return (directory_ / "checkpoint").string();
  }

  // See texture_.
  [[nodiscard]] const std::string& TexturePath() const { return texture_; }

  // The test's own directory, with every symlink on the way resolved.
  [[nodiscard]] std::filesystem::path Directory() const {
    return std::filesystem::canonical(directory_);
  }

  // The run as its checkpoint stores it, its scene the test's scene.usda by
  // its canonical path, literally: absolute and with no symlink.
  [[nodiscard]] StoredCheckpoint StoredWithSceneFile() const {
    StoredCheckpoint stored = Stored();
    stored.identity.scene = (Directory() / "scene.usda").string();
    return stored;
  }

  // The identity of the run, as the command and the stage give it when
  // nothing changed.
  [[nodiscard]] static CheckpointIdentity Identity() {
    return {
        .umbra = "0.4.0",
        .commit = "1a2b3c4",
        .scene = "shots/kitchen.usda",
        .settings = "/Render/final",
        .layers =
            {
                {
                    .identifier = "/shots/kitchen.usda",
                    .sha1 = "da39a3ee5e6b4b0d3255bfef95601890afd80709",
                },
                {
                    .identifier = "/assets/table layout.usdc",
                    .sha1 = "2fd4e1c67a2d28fced849ee1bb76e7391b93eb12",
                },
            },
    };
  }

 private:
  // The test's own directory, named after it, removed when it ends.
  std::filesystem::path directory_;
  // The texture's absolute path, in directory_, which the stored run lists
  // among the textures its devices held.
  std::string texture_;
};

// The working directory changed to another for as long as it lives.
class WorkingDirectory {
 public:
  explicit WorkingDirectory(const std::filesystem::path& path)
      : previous_(std::filesystem::current_path()) {
    std::filesystem::current_path(path);
  }
  WorkingDirectory(const WorkingDirectory&) = delete;
  WorkingDirectory& operator=(const WorkingDirectory&) = delete;
  WorkingDirectory(WorkingDirectory&&) = delete;
  WorkingDirectory& operator=(WorkingDirectory&&) = delete;
  ~WorkingDirectory() { std::filesystem::current_path(previous_); }

 private:
  // The working directory before, restored at the end.
  std::filesystem::path previous_;
};

// Expects `checked` to be a refusal of the resume whose message holds every
// one of `parts`: what changed, what it was and what it is.
void ExpectRefused(const std::expected<void, core::Error>& checked,
                   std::initializer_list<std::string_view> parts) {
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code(), core::ErrorCode::kInvalidArgument);
  for (const std::string_view part : parts) {
    EXPECT_NE(checked.error().message().find(part), std::string_view::npos)
        << "'" << checked.error().message() << "' lacks '" << part << "'";
  }
}

TEST_F(ResumeTest, AcceptsARunThatDidNotChange) {
  const auto checked = CheckSameRun(Stored(), Identity());

  EXPECT_TRUE(checked.has_value()) << checked.error().message();
}

TEST_F(ResumeTest, AcceptsARunThatDidNotChangeAsItsCheckpointFileKeepsIt) {
  // As umbra does at startup, and on one thread: see checkpoint_test.cc.
  ASSERT_TRUE(ext::oiio::Initialize().has_value());
  OIIO::attribute("threads", 1);
  delegate::CheckpointFrame frame = Stored().frame;
  frame.products = {
      {
          .file = "kitchen.exr",
          .resolution = {2, 2},
          .data_origin = {0, 0},
          .data_size = {2, 2},
          .samples_per_pixel = 8,
          .ranges = device::PassRanges{{.first = 0, .end = 4}},
          .vars = {{.name = "color",
                    .channels = 3,
                    .means = std::vector<float>(std::size_t{2} * 2 * 3, 0.5F)}},
      },
  };
  ASSERT_TRUE(WriteCheckpoint(CheckpointPath(), Identity(), frame).has_value());

  const auto stored = ReadCheckpoint(CheckpointPath());
  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  const auto checked = CheckSameRun(*stored, Identity());

  EXPECT_TRUE(checked.has_value()) << checked.error().message();
}

TEST_F(ResumeTest, RefusesAnotherVersionOfUmbra) {
  CheckpointIdentity now = Identity();
  now.umbra = "0.5.0";

  ExpectRefused(CheckSameRun(Stored(), now),
                {"umbra's version", "0.4.0", "0.5.0"});
}

TEST_F(ResumeTest, RefusesUmbraBuiltFromAnotherCommit) {
  CheckpointIdentity now = Identity();
  now.commit = "9f8e7d6";

  ExpectRefused(CheckSameRun(Stored(), now), {"commit", "1a2b3c4", "9f8e7d6"});
}

TEST_F(ResumeTest, RefusesUmbraOfAnUnknownCommitNamingItNone) {
  CheckpointIdentity now = Identity();
  now.commit = "";

  ExpectRefused(CheckSameRun(Stored(), now), {"commit", "1a2b3c4", "none"});
}

TEST_F(ResumeTest, RefusesAnotherScene) {
  CheckpointIdentity now = Identity();
  now.scene = "shots/garden.usda";

  ExpectRefused(CheckSameRun(Stored(), now),
                {"scene", "shots/kitchen.usda", "shots/garden.usda"});
}

TEST_F(ResumeTest, AcceptsTheSceneNamedFromTheWorkingDirectory) {
  const WorkingDirectory working(Directory());
  CheckpointIdentity now = Identity();
  now.scene = CanonicalScenePath("./scene.usda");

  const auto checked = CheckSameRun(StoredWithSceneFile(), now);

  EXPECT_TRUE(checked.has_value()) << checked.error().message();
}

TEST_F(ResumeTest, AcceptsTheSceneNamedByAnotherAbsolutePath) {
  CheckpointIdentity now = Identity();
  now.scene = CanonicalScenePath((Directory() / "." / "scene.usda").string());

  const auto checked = CheckSameRun(StoredWithSceneFile(), now);

  EXPECT_TRUE(checked.has_value()) << checked.error().message();
}

TEST_F(ResumeTest, AcceptsTheSceneNamedThroughASymlinkedDirectory) {
  // The same file name, so the same run directory, as a resume needs.
  std::filesystem::create_directory_symlink(Directory(),
                                            Directory() / "linked");
  CheckpointIdentity now = Identity();
  now.scene =
      CanonicalScenePath((Directory() / "linked" / "scene.usda").string());

  const auto checked = CheckSameRun(StoredWithSceneFile(), now);

  EXPECT_TRUE(checked.has_value()) << checked.error().message();
}

TEST_F(ResumeTest, RefusesASceneOfTheSameNameInAnotherDirectory) {
  std::filesystem::create_directory(Directory() / "other");
  std::ofstream(Directory() / "other" / "scene.usda") << "#usda 1.0\n";
  CheckpointIdentity now = Identity();
  now.scene =
      CanonicalScenePath((Directory() / "other" / "scene.usda").string());

  ExpectRefused(CheckSameRun(StoredWithSceneFile(), now),
                {"scene", (Directory() / "scene.usda").string(),
                 (Directory() / "other" / "scene.usda").string()});
}

TEST_F(ResumeTest, RefusesOtherRenderSettings) {
  CheckpointIdentity now = Identity();
  now.settings = "/Render/preview";

  ExpectRefused(CheckSameRun(Stored(), now),
                {"render settings", "/Render/final", "/Render/preview"});
}

TEST_F(ResumeTest, RefusesALayerWhoseDigestChanged) {
  CheckpointIdentity now = Identity();
  now.layers.at(1).sha1 = "de9f2c7fd25e1b3afad3e85a0bd17d9b100db4b3";

  ExpectRefused(CheckSameRun(Stored(), now),
                {"the layer /assets/table layout.usdc changed",
                 "2fd4e1c67a2d28fced849ee1bb76e7391b93eb12",
                 "de9f2c7fd25e1b3afad3e85a0bd17d9b100db4b3"});
}

TEST_F(ResumeTest, RefusesAStageThatLostALayer) {
  CheckpointIdentity now = Identity();
  now.layers.pop_back();

  ExpectRefused(CheckSameRun(Stored(), now),
                {"/assets/table layout.usdc", "no longer in the stage"});
}

TEST_F(ResumeTest, RefusesAStageThatGainedALayer) {
  CheckpointIdentity now = Identity();
  now.layers.push_back({
      .identifier = "/assets/lamp.usda",
      .sha1 = "c3499c2729730a7f807efb8676a92dcb6f8a3f8f",
  });

  ExpectRefused(CheckSameRun(Stored(), now),
                {"/assets/lamp.usda", "did not have"});
}

TEST_F(ResumeTest, RefusesATextureWhoseSizeChanged) {
  // A byte longer, modified at the same time.
  ASSERT_NO_FATAL_FAILURE(
      WriteTexture("textures!", kModifiedSeconds, kModifiedNanoseconds));

  ExpectRefused(CheckSameRun(Stored(), Identity()),
                {TexturePath(), "8 bytes, modified at 1700000000000000123 ns",
                 "9 bytes, modified at 1700000000000000123 ns"});
}

TEST_F(ResumeTest, RefusesATextureWhoseModificationTimeChanged) {
  // The same bytes, saved again a second later.
  ASSERT_NO_FATAL_FAILURE(
      WriteTexture(kTexture, kModifiedSeconds + 1, kModifiedNanoseconds));

  ExpectRefused(CheckSameRun(Stored(), Identity()),
                {TexturePath(), "8 bytes, modified at 1700000000000000123 ns",
                 "8 bytes, modified at 1700000001000000123 ns"});
}

TEST_F(ResumeTest, RefusesATextureNoLongerOnTheDisk) {
  std::filesystem::remove(TexturePath());

  ExpectRefused(CheckSameRun(Stored(), Identity()),
                {TexturePath(), "8 bytes, modified at 1700000000000000123 ns",
                 "0 bytes, modified at 0 ns"});
}

}  // namespace
}  // namespace umbra::umbra
