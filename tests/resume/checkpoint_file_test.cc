// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the checkpoint's file, include/umbra/resume/checkpoint_file.h,
// and of its reading back, include/umbra/resume/resume.h. A resumed run is
// the run that stopped only when it gets back exactly what was written: a
// checkpoint of two frames in progress, whose products have resolutions,
// data windows and ranges of passes of their own, one of them not started,
// is read back equal, field by field and mean by mean, with the run's
// identity. A file that is no checkpoint, truncated, of another program, or
// not OpenEXR at all, is refused with an error, and never read as one.

#include "umbra/resume/checkpoint_file.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "scratch_directory.h"
#include "umbra/core/error.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/session.h"
#include "umbra/device/device.h"
#include "umbra/ext/oiio/oiio.h"
#include "umbra/resume/resume.h"

namespace umbra::resume {
namespace {

using ::umbra::core::ErrorCode;

// A var of `channels` values per pixel over a data window of `pixels`
// pixels, whose means differ from pixel to pixel and from var to var, so
// that a part read into the wrong var or the wrong order shows.
delegate::CheckpointVar VarOf(std::string name, std::uint32_t channels,
                              std::size_t pixels, float offset) {
  delegate::CheckpointVar var{
      .name = std::move(name),
      .channels = channels,
      .means = std::vector<float>(pixels * channels),
  };
  for (std::size_t index = 0; index < var.means.size(); ++index) {
    var.means.at(index) = offset + (0.25F * static_cast<float>(index));
  }
  return var;
}

// The pixels of a data window of `size`.
std::size_t PixelsOf(const std::array<std::int32_t, 2>& size) {
  return static_cast<std::size_t>(size.at(0)) *
         static_cast<std::size_t>(size.at(1));
}

// The identity of a run of two layers, one a file and one anonymous.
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
              {.identifier = "anon:0x5634:session.usda",
               .sha1 = "a9993e364706816aba3e25717850c26c9cd0d89d"},
          },
  };
}

// Two frames in progress, 1001 and the one after it, of two products of
// resolutions of their own: in 1001 both render, the first with passes
// that have a gap, as a crash's periodic checkpoint leaves them, the second
// over a data window inside its image; in 1002 the first has not started,
// and the second has rendered its first passes.
std::vector<delegate::CheckpointFrame> TwoFrames() {
  const std::vector<delegate::FileStamp> files = {
      {.path = "/textures/wood.exr",
       .bytes = 1'048'576,
       .modified_ns = 1'700'000'000'123'456'789},
      {.path = "/textures/<UDIM>.exr", .bytes = 0, .modified_ns = 0},
  };
  delegate::CheckpointProduct beauty{
      .file = "beauty.1001.exr",
      .resolution = {4, 2},
      .data_origin = {0, 0},
      .data_size = {4, 2},
      .samples_per_pixel = 16,
      .ranges = {{.first = 0, .end = 4}, {.first = 8, .end = 12}},
      .vars = {},
  };
  beauty.vars.push_back(VarOf("color", 4, PixelsOf(beauty.data_size), 0.5F));
  beauty.vars.push_back(VarOf("albedo", 3, PixelsOf(beauty.data_size), 7.0F));
  delegate::CheckpointProduct depth{
      .file = "depth.1001.exr",
      .resolution = {2, 3},
      .data_origin = {1, 1},
      .data_size = {1, 2},
      .samples_per_pixel = 8,
      .ranges = {{.first = 0, .end = 8}},
      .vars = {},
  };
  depth.vars.push_back(VarOf("depth", 1, PixelsOf(depth.data_size), 3.0F));
  delegate::CheckpointFrame oldest{
      .frame = 1001.0,
      .products = {beauty, depth},
      .files = files,
  };
  delegate::CheckpointProduct waiting = beauty;
  waiting.file.clear();
  waiting.ranges = {};
  for (delegate::CheckpointVar& var : waiting.vars) {
    std::ranges::fill(var.means, 0.0F);
  }
  delegate::CheckpointProduct started = depth;
  started.file = "depth.1002.exr";
  started.ranges = {{.first = 0, .end = 2}};
  delegate::CheckpointFrame next{
      .frame = 1002.0,
      .products = {waiting, started},
      .files = files,
  };
  return {oldest, next};
}

// Expects `read` to be `written`, product by product and var by var.
void ExpectSameFrame(const delegate::CheckpointFrame& read,
                     const delegate::CheckpointFrame& written) {
  EXPECT_EQ(read.frame, written.frame);
  ASSERT_EQ(read.files.size(), written.files.size());
  for (std::size_t index = 0; index < read.files.size(); ++index) {
    EXPECT_EQ(read.files.at(index).path, written.files.at(index).path);
    EXPECT_EQ(read.files.at(index).bytes, written.files.at(index).bytes);
    EXPECT_EQ(read.files.at(index).modified_ns,
              written.files.at(index).modified_ns);
  }
  ASSERT_EQ(read.products.size(), written.products.size());
  for (std::size_t index = 0; index < read.products.size(); ++index) {
    const delegate::CheckpointProduct& got = read.products.at(index);
    const delegate::CheckpointProduct& want = written.products.at(index);
    EXPECT_EQ(got.file, want.file) << index;
    EXPECT_EQ(got.resolution, want.resolution) << index;
    EXPECT_EQ(got.data_origin, want.data_origin) << index;
    EXPECT_EQ(got.data_size, want.data_size) << index;
    EXPECT_EQ(got.samples_per_pixel, want.samples_per_pixel) << index;
    EXPECT_EQ(got.ranges, want.ranges) << index;
    ASSERT_EQ(got.vars.size(), want.vars.size()) << index;
    for (std::size_t var = 0; var < got.vars.size(); ++var) {
      EXPECT_EQ(got.vars.at(var).name, want.vars.at(var).name);
      EXPECT_EQ(got.vars.at(var).channels, want.vars.at(var).channels);
      // float32 in the file, as in memory: the means come back exactly.
      EXPECT_EQ(got.vars.at(var).means, want.vars.at(var).means);
    }
  }
}

// Expects `read` to be the run `written`.
void ExpectSameIdentity(const CheckpointIdentity& read,
                        const CheckpointIdentity& written) {
  EXPECT_EQ(read.umbra, written.umbra);
  EXPECT_EQ(read.commit, written.commit);
  EXPECT_EQ(read.scene, written.scene);
  EXPECT_EQ(read.settings, written.settings);
  ASSERT_EQ(read.layers.size(), written.layers.size());
  for (std::size_t index = 0; index < read.layers.size(); ++index) {
    EXPECT_EQ(read.layers.at(index).identifier,
              written.layers.at(index).identifier);
    EXPECT_EQ(read.layers.at(index).sha1, written.layers.at(index).sha1);
  }
}

TEST(CheckpointFileTest, ReadsBackTwoFramesInProgressAsWritten) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  const std::vector<delegate::CheckpointFrame> frames = TwoFrames();

  const auto written = WriteCheckpoint(path, RunIdentity(), frames);
  ASSERT_TRUE(written.has_value()) << written.error().message();
  EXPECT_EQ(written->bytes, std::filesystem::file_size(path));
  EXPECT_FALSE(std::filesystem::exists(path + ".tmp"));

  const auto stored = ReadCheckpoint(path);
  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  ExpectSameIdentity(stored->identity, RunIdentity());
  ASSERT_EQ(stored->frames.size(), 2U);
  ExpectSameFrame(stored->frames.at(0), frames.at(0));
  ExpectSameFrame(stored->frames.at(1), frames.at(1));
}

TEST(CheckpointFileTest, ReadsBackTheDefaultTime) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  std::vector<delegate::CheckpointFrame> frames = TwoFrames();
  frames.resize(1);
  frames.front().frame = std::nullopt;

  ASSERT_TRUE(WriteCheckpoint(path, RunIdentity(), frames).has_value());
  const auto stored = ReadCheckpoint(path);

  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  ASSERT_EQ(stored->frames.size(), 1U);
  ExpectSameFrame(stored->frames.front(), frames.front());
}

TEST(CheckpointFileTest, WritesOverTheLastCheckpoint) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  std::vector<delegate::CheckpointFrame> frames = TwoFrames();
  ASSERT_TRUE(WriteCheckpoint(path, RunIdentity(), frames).has_value());
  frames.resize(1);
  frames.front().products.front().ranges = {{.first = 0, .end = 12}};

  ASSERT_TRUE(WriteCheckpoint(path, RunIdentity(), frames).has_value());
  const auto stored = ReadCheckpoint(path);

  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  ASSERT_EQ(stored->frames.size(), 1U);
  ExpectSameFrame(stored->frames.front(), frames.front());
}

TEST(CheckpointFileTest, RefusesMoreFramesThanAreInProgress) {
  const ScratchDirectory scratch;
  std::vector<delegate::CheckpointFrame> frames = TwoFrames();
  frames.push_back(frames.back());

  const auto written = WriteCheckpoint((scratch.path() / "checkpoint").string(),
                                       RunIdentity(), frames);

  ASSERT_FALSE(written.has_value());
  EXPECT_EQ(written.error().code(), ErrorCode::kInternal);
  EXPECT_FALSE(std::filesystem::exists(scratch.path() / "checkpoint"));
}

TEST(CheckpointFileTest, RefusesFramesWithNoVar) {
  const ScratchDirectory scratch;
  const std::vector<delegate::CheckpointFrame> frames = {
      {.frame = 1.0, .products = {}, .files = {}},
  };

  const auto written = WriteCheckpoint((scratch.path() / "checkpoint").string(),
                                       RunIdentity(), frames);

  ASSERT_FALSE(written.has_value());
  EXPECT_EQ(written.error().code(), ErrorCode::kInternal);
}

TEST(CheckpointFileTest, ReadingNoFileFailsAsNotFound) {
  const ScratchDirectory scratch;

  const auto stored = ReadCheckpoint((scratch.path() / "checkpoint").string());

  ASSERT_FALSE(stored.has_value());
  EXPECT_EQ(stored.error().code(), ErrorCode::kNotFound);
}

TEST(CheckpointFileTest, RefusesATruncatedFile) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  ASSERT_TRUE(WriteCheckpoint(path, RunIdentity(), TwoFrames()).has_value());
  // Cut where a crash of a copy, or a full disk, would: past the headers,
  // within the pixels, and within the headers.
  const std::uintmax_t bytes = std::filesystem::file_size(path);
  for (const std::uintmax_t kept :
       {bytes - 16, bytes / 2, std::uintmax_t{40}}) {
    std::filesystem::resize_file(path, kept);

    const auto stored = ReadCheckpoint(path);

    EXPECT_FALSE(stored.has_value()) << kept << " bytes";
  }
}

TEST(CheckpointFileTest, RefusesAFileThatIsNotOpenExr) {
  const ScratchDirectory scratch;
  const std::filesystem::path path = scratch.path() / "checkpoint";
  std::ofstream(path) << "frame 1001, 4 of 16 passes\n";

  const auto stored = ReadCheckpoint(path.string());

  ASSERT_FALSE(stored.has_value());
  EXPECT_EQ(stored.error().code(), ErrorCode::kUnavailable);
}

TEST(CheckpointFileTest, RefusesAnOpenExrFileOfAnotherProgram) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  const std::array<std::string_view, 1> channels = {"Y"};
  const std::vector<float> pixels(4, 0.5F);
  const std::array<ext::oiio::ExrLayer, 1> layers = {{{
      .name = "luminance",
      .channels = channels,
      .format = ext::oiio::ChannelFormat::kFloat,
      .pixels = pixels,
  }}};
  const std::array<ext::oiio::ExrAttribute, 1> attributes = {
      {{.name = "owner", .value = "someone else"}},
  };
  const std::array<ext::oiio::ExrPart, 1> parts = {{{
      .name = "luminance",
      .resolution = {2, 2},
      .data_origin = {0, 0},
      .data_size = {2, 2},
      .layers = layers,
      .attributes = attributes,
  }}};
  ASSERT_TRUE(ext::oiio::WriteMultipartExr(path, parts).has_value());

  const auto stored = ReadCheckpoint(path);

  ASSERT_FALSE(stored.has_value());
  EXPECT_EQ(stored.error().code(), ErrorCode::kUnavailable);
  EXPECT_TRUE(stored.error().message().contains("identity of its run"))
      << stored.error().message();
}

TEST(CheckpointFileTest, RemovesTheCheckpointAndItsTemporaryFile) {
  const ScratchDirectory scratch;
  const std::filesystem::path path = scratch.path() / "checkpoint";
  std::ofstream(path) << "a checkpoint";
  std::ofstream(path.string() + ".tmp") << "a checkpoint half written";
  std::ofstream(scratch.path() / "beauty.1001.exr") << "a frame";

  ASSERT_TRUE(RemoveCheckpoint(path.string()).has_value());

  EXPECT_FALSE(std::filesystem::exists(path));
  EXPECT_FALSE(std::filesystem::exists(path.string() + ".tmp"));
  EXPECT_TRUE(std::filesystem::exists(scratch.path() / "beauty.1001.exr"));
  // A run with no checkpoint, such as one of --no-checkpoint, removes none.
  EXPECT_TRUE(RemoveCheckpoint(path.string()).has_value());
}

TEST(CheckpointFileTest, DigestsALayerByItsFileOrItsText) {
  const ScratchDirectory scratch;
  const std::filesystem::path file = scratch.path() / "shot.usda";
  std::ofstream(file) << "#usda 1.0\n";
  const std::array<delegate::LayerSource, 2> layers = {{
      {.identifier = file.string(), .file = file.string(), .text = {}},
      {.identifier = "anon:session", .file = {}, .text = "#usda 1.0\n"},
  }};

  const auto digests = DigestLayers(layers);

  ASSERT_TRUE(digests.has_value()) << digests.error().message();
  ASSERT_EQ(digests->size(), 2U);
  EXPECT_EQ(digests->at(0).identifier, file.string());
  EXPECT_EQ(digests->at(1).identifier, "anon:session");
  // The same bytes, whether read from the file or held as text.
  EXPECT_EQ(digests->at(0).sha1, digests->at(1).sha1);
  EXPECT_EQ(digests->at(0).sha1.size(), 40U);
}

TEST(CheckpointFileTest, DigestingALayerThatCannotBeReadFails) {
  const ScratchDirectory scratch;
  const std::string missing = (scratch.path() / "gone.usda").string();
  const std::array<delegate::LayerSource, 1> layers = {
      {{.identifier = missing, .file = missing, .text = {}}},
  };

  EXPECT_FALSE(DigestLayers(layers).has_value());
}

TEST(CheckpointFileTest, GivesEverySpellingOfASceneOnePath) {
  const ScratchDirectory scratch;
  std::filesystem::create_directories(scratch.path() / "shots");
  const std::filesystem::path scene = scratch.path() / "shots" / "shot.usda";
  std::ofstream(scene) << "#usda 1.0\n";
  std::filesystem::create_directory_symlink(scratch.path() / "shots",
                                            scratch.path() / "link");

  const std::string canonical = CanonicalScenePath(scene.string());

  EXPECT_TRUE(std::filesystem::path(canonical).is_absolute());
  EXPECT_EQ(CanonicalScenePath(
                (scratch.path() / "shots/../shots/shot.usda").string()),
            canonical);
  EXPECT_EQ(CanonicalScenePath((scratch.path() / "link/shot.usda").string()),
            canonical);
}

}  // namespace
}  // namespace umbra::resume
