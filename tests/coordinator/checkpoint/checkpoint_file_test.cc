// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the checkpoint's file
// (include/umbra/coordinator/checkpoint/checkpoint_file.h), and of reading it
// back (include/umbra/coordinator/checkpoint/resume.h).
//
// Nothing lost. A resumed run gives the images of a run that never stopped only
// when it gets back exactly what was written. So the tests write a checkpoint
// of a frame in progress, and read it back. The products of that frame differ
// in resolution, data window and pass ranges, and one of them has not started.
// What is read must equal what was written: the run's identity, and the frame,
// field by field and mean by mean.
//
// The commit. The file holds the build's commit abbreviated
// (include/umbra/base/core/build.h), whether the run's build holds it whole or
// abbreviated.
//
// Zones. A product's passes are kept per zone, and a pixel in no zone holds
// none. The header's umbra:passes is the fewest passes any pixel holds.
//
// The same bytes. The same run and frame write the same bytes. One attribute is
// left out of that comparison: `capDate`, the time of the write, to the second.
//
// Nothing invented. A file that is not a whole checkpoint must be refused with
// an error. If umbra took it for one, the resumed run would add its samples to
// numbers that mean nothing. The cases are a file cut short, another program's
// OpenEXR file, a file that is not OpenEXR at all, and headers that contradict
// themselves.
//
// The kind of device alone. The kind reads back without the pixels, since a
// dry run asks it of many checkpoints.

#include "umbra/coordinator/checkpoint/checkpoint_file.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "scratch_directory.h"
#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"
#include "umbra/base/math/projection.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/product/film_value.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/checkpoint/resume.h"
#include "umbra/device/pipeline/device.h"

namespace umbra::coordinator::checkpoint {
namespace {

using ::umbra::base::core::ErrorCode;

// The passes from `first` up to, and not including, `end`.
contract::film::PassBatch Passes(std::uint32_t first, std::uint32_t end) {
  return {
      .first = base::quantity::PassIndex(first),
      .end = base::quantity::PassIndex(end),
  };
}

// The zone of the image tiles [first, end).
contract::product::Zone ZoneOf(std::uint32_t first, std::uint32_t end) {
  return {
      .first = base::quantity::ImageTileIndex(first),
      .end = base::quantity::ImageTileIndex(end),
  };
}

// `ranges` in the one image tile of an image of at most 16 × 16 pixels.
contract::film::ZonePasses InOneImageTile(contract::film::PassRanges ranges) {
  return {ZoneOf(0, 1), ranges};
}

// A var of `channels` values per pixel, over a data window of `pixels`
// pixels. Its first value is `offset`, and each value is 0.25 above the one
// before. So the test fails if a part is read into the wrong var, or in the
// wrong order.
CheckpointVar VarOf(std::string name, std::uint32_t channels,
                    std::size_t pixels, float offset) {
  CheckpointVar var{
      .name = std::move(name),
      .channels = base::quantity::ChannelCount(channels),
      .value = contract::product::FilmValue::kAsShown,
      .means = std::vector<float>(pixels * channels),
  };
  for (std::size_t index = 0; index < var.means.size(); ++index) {
    var.means.at(index) = offset + (0.25F * static_cast<float>(index));
  }
  return var;
}

// The count of pixels of a data window of `size`.
std::size_t PixelsOf(const std::array<std::int32_t, 2>& size) {
  return static_cast<std::size_t>(size.at(0)) *
         static_cast<std::size_t>(size.at(1));
}

// The identity of a run of two layers, one a file and one anonymous. The path
// of its color configuration holds spaces, which the file must keep.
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
              {.identifier = "anon:0x5634:session.usda",
               .sha1 = "a9993e364706816aba3e25717850c26c9cd0d89d"},
          },
      .color_config = {.source = "/color configs/show  a/aces.ocio",
                       .sha1 = "84983e441c3bd26ebaae4aa1f95129e5e54670f1"},
  };
}

// The frame in progress 1001, of three products, each with its own
// resolution:
// 1. beauty, whose passes have a gap, as when one render node has sent its
//    passes and another has not;
// 2. depth, over a data window inside its image;
// 3. a third product that has not started.
CheckpointFrame AFrame() {
  const std::vector<FileStamp> files = {
      {.path = "/textures/wood.exr",
       .bytes = base::quantity::kMiB,
       .modified = std::chrono::sys_time<std::chrono::nanoseconds>(
           std::chrono::nanoseconds(1'700'000'000'123'456'789))},
      {.path = "/textures/<UDIM>.exr",
       .bytes = base::quantity::Bytes(),
       .modified = {}},
  };
  CheckpointProduct beauty{
      .file = "beauty.1001.exr",
      .resolution = {4, 2},
      .data_origin = {0, 0},
      .data_size = {4, 2},
      .samples_per_pixel = base::quantity::SampleCount(16),
      .ranges = InOneImageTile({Passes(0, 4), Passes(8, 12)}),
      .view = {},
      .samples = std::vector<float>(8, 8.0F),
      .vars = {},
  };
  // Numbers that no short decimal text holds, so the test sees a digit lost.
  std::array<double, 16> rows{};
  for (std::size_t index = 0; index < rows.size(); ++index) {
    rows.at(index) = static_cast<double>(index + 1) / 3.0;
  }
  beauty.view = {
      .world_to_camera =
          base::math::Transformd<base::math::World,
                                 base::math::Camera>::FromRows(rows),
      .world_to_ndc =
          base::math::Projectiond<base::math::World>::FromRows(rows),
      .pixel_aspect_ratio = 4.0 / 3.0,
  };
  // A pixel that took fewer samples than the others keeps its own count.
  beauty.samples.at(5) = 3.0F;
  beauty.vars.push_back(VarOf("color", 4, PixelsOf(beauty.data_size), 0.5F));
  beauty.vars.back().value = contract::product::FilmValue::kXyz;
  beauty.vars.push_back(VarOf("albedo", 3, PixelsOf(beauty.data_size), 7.0F));
  CheckpointProduct depth{
      .file = "depth.1001.exr",
      .resolution = {2, 3},
      .data_origin = {1, 1},
      .data_size = {1, 2},
      .samples_per_pixel = base::quantity::SampleCount(8),
      .ranges = InOneImageTile({Passes(0, 8)}),
      .view = {},
      .samples = std::vector<float>(2, 8.0F),
      .vars = {},
  };
  depth.vars.push_back(VarOf("depth", 1, PixelsOf(depth.data_size), 3.0F));
  CheckpointProduct waiting = beauty;
  waiting.file.clear();
  waiting.ranges = {};
  std::ranges::fill(waiting.samples, 0.0F);
  for (CheckpointVar& var : waiting.vars) {
    std::ranges::fill(var.means, 0.0F);
  }
  return {
      .time_code = base::quantity::TimeCode(1001.0),
      .products = {beauty, depth, waiting},
      .files = files,
  };
}

// Expects `read` to be `written`, product by product and var by var.
void ExpectSameFrame(const CheckpointFrame& read,
                     const CheckpointFrame& written) {
  EXPECT_EQ(read.time_code, written.time_code);
  ASSERT_EQ(read.files.size(), written.files.size());
  for (std::size_t index = 0; index < read.files.size(); ++index) {
    EXPECT_EQ(read.files.at(index).path, written.files.at(index).path);
    EXPECT_EQ(read.files.at(index).bytes, written.files.at(index).bytes);
    EXPECT_EQ(read.files.at(index).modified, written.files.at(index).modified);
  }
  ASSERT_EQ(read.products.size(), written.products.size());
  for (std::size_t index = 0; index < read.products.size(); ++index) {
    const CheckpointProduct& got = read.products.at(index);
    const CheckpointProduct& want = written.products.at(index);
    EXPECT_EQ(got.file, want.file) << index;
    EXPECT_EQ(got.resolution, want.resolution) << index;
    EXPECT_EQ(got.data_origin, want.data_origin) << index;
    EXPECT_EQ(got.data_size, want.data_size) << index;
    EXPECT_EQ(got.samples_per_pixel, want.samples_per_pixel) << index;
    EXPECT_EQ(got.ranges, want.ranges) << index;
    EXPECT_EQ(got.view.world_to_camera.Rows(), want.view.world_to_camera.Rows())
        << index;
    EXPECT_EQ(got.view.world_to_ndc.Rows(), want.view.world_to_ndc.Rows())
        << index;
    EXPECT_EQ(got.view.pixel_aspect_ratio, want.view.pixel_aspect_ratio)
        << index;
    EXPECT_EQ(got.samples, want.samples) << index;
    ASSERT_EQ(got.vars.size(), want.vars.size()) << index;
    for (std::size_t var = 0; var < got.vars.size(); ++var) {
      EXPECT_EQ(got.vars.at(var).name, want.vars.at(var).name);
      EXPECT_EQ(got.vars.at(var).channels, want.vars.at(var).channels);
      EXPECT_EQ(got.vars.at(var).value, want.vars.at(var).value);
      // The file holds float32, as memory does, so the means come back
      // exactly.
      EXPECT_EQ(got.vars.at(var).means, want.vars.at(var).means);
    }
  }
}

// Expects `read` to be the run `written`.
void ExpectSameIdentity(const CheckpointIdentity& read,
                        const CheckpointIdentity& written) {
  EXPECT_EQ(read.build.version, written.build.version);
  EXPECT_EQ(read.build.commit, written.build.commit);
  EXPECT_EQ(read.scene, written.scene);
  EXPECT_EQ(read.settings, written.settings);
  EXPECT_EQ(read.kind, written.kind);
  ASSERT_EQ(read.layers.size(), written.layers.size());
  for (std::size_t index = 0; index < read.layers.size(); ++index) {
    EXPECT_EQ(read.layers.at(index).identifier,
              written.layers.at(index).identifier);
    EXPECT_EQ(read.layers.at(index).sha1, written.layers.at(index).sha1);
  }
  EXPECT_EQ(read.color_config, written.color_config);
}

// A checkpoint reads back exactly as written: the run's identity, and the
// frame in progress of AFrame, mean by mean.
TEST(CheckpointFileTest, ReadsBackTheFrameInProgressAsWritten) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  const CheckpointFrame frame = AFrame();

  const auto written = WriteCheckpoint(path, RunIdentity(), frame);
  ASSERT_TRUE(written.has_value()) << written.error().message();
  EXPECT_EQ(written->bytes,
            base::quantity::Bytes(std::filesystem::file_size(path)));
  EXPECT_FALSE(std::filesystem::exists(path + ".tmp"));

  const auto stored = ReadCheckpoint(path);
  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  ExpectSameIdentity(stored->identity, RunIdentity());
  ExpectSameFrame(stored->frame, frame);
}

// The bytes of the file at `path`, with the time of every header zeroed.
// OpenImageIO writes the time as the `capDate` attribute of each part: a
// string of 19 characters, "2026:12:19 14:13:09". Two writes of one
// checkpoint differ there when a second passes between them.
std::string BytesOf(const std::string& path) {
  using std::string_view_literals::operator""sv;
  // The attribute's name, its type and the length of its value.
  constexpr std::string_view kCapDate = "capDate\0string\0\x13\0\0\0"sv;
  constexpr std::size_t kDateLength = 19;
  std::ifstream stream(path, std::ios::binary);
  std::string bytes{std::istreambuf_iterator<char>(stream),
                    std::istreambuf_iterator<char>()};
  for (std::size_t at = bytes.find(kCapDate); at != std::string::npos;
       at = bytes.find(kCapDate, at + kCapDate.size())) {
    bytes.replace(at + kCapDate.size(), kDateLength, kDateLength, '0');
  }
  return bytes;
}

// The file holds the commit abbreviated: its first 12 digits, and its mark
// of a tree with changes. A run whose build holds the whole hash reads back
// with the abbreviated one, and with its version whole.
TEST(CheckpointFileTest, HoldsTheCommitOfTheBuildAbbreviated) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  CheckpointIdentity identity = RunIdentity();
  identity.build = {
      .version = "1.4.0",
      .commit = "0123456789abcdef0123456789abcdef01234567-dirty",
  };

  ASSERT_TRUE(WriteCheckpoint(path, identity, AFrame()).has_value());
  const auto stored = ReadCheckpoint(path);

  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  EXPECT_EQ(stored->identity.build.version, "1.4.0");
  EXPECT_EQ(stored->identity.build.commit, "0123456789ab-dirty");
}

// The same run and frame write the same bytes, but for the time of the
// write. The whole hash and its abbreviation name one commit, so they
// write the same bytes too.
TEST(CheckpointFileTest, WritesTheSameBytesForTheSameRunAndFrame) {
  const ScratchDirectory scratch;
  const std::string first = (scratch.path() / "first").string();
  const std::string second = (scratch.path() / "second").string();
  const std::string abbreviated = (scratch.path() / "abbreviated").string();
  CheckpointIdentity whole = RunIdentity();
  whole.build.commit = "0123456789abcdef0123456789abcdef01234567";
  CheckpointIdentity cut = RunIdentity();
  cut.build.commit = "0123456789ab";

  ASSERT_TRUE(WriteCheckpoint(first, whole, AFrame()).has_value());
  ASSERT_TRUE(WriteCheckpoint(second, whole, AFrame()).has_value());
  ASSERT_TRUE(WriteCheckpoint(abbreviated, cut, AFrame()).has_value());

  const std::string bytes = BytesOf(first);
  EXPECT_EQ(bytes.size(), std::filesystem::file_size(first));
  EXPECT_TRUE(bytes == BytesOf(second));
  EXPECT_TRUE(bytes == BytesOf(abbreviated));
}

// The value of the attribute `name` of `part`, or none when `part` has no
// such attribute.
template <typename T>
std::optional<T> AttributeOf(const base::bridge::oiio::ExrReadPart& part,
                             std::string_view name) {
  const auto found = std::ranges::find(
      part.attributes, name, &base::bridge::oiio::ExrReadAttribute::name);
  if (found == part.attributes.end() ||
      !std::holds_alternative<T>(found->value)) {
    return std::nullopt;
  }
  return std::get<T>(found->value);
}

// A part's header gives the numbers of its product in the types that the layout
// says, whatever types hold them in memory. The product's index, its samples
// per pixel and its passes are 32-bit integers, and its pass ranges are text.
// The case reads the header of beauty's first part, without ReadCheckpoint.
TEST(CheckpointFileTest, WritesAProductsNumbersAsTheFileHoldsThem) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  ASSERT_TRUE(WriteCheckpoint(path, RunIdentity(), AFrame()).has_value());

  const auto parts = base::bridge::oiio::ReadMultipartExr(path);

  ASSERT_TRUE(parts.has_value()) << parts.error().message();
  ASSERT_FALSE(parts->empty());
  const base::bridge::oiio::ExrReadPart& beauty = parts->front();
  EXPECT_EQ(AttributeOf<std::int32_t>(beauty, "umbra:product"), 0);
  EXPECT_EQ(AttributeOf<std::int32_t>(beauty, "umbra:samplesPerPixel"), 16);
  EXPECT_EQ(AttributeOf<std::int32_t>(beauty, "umbra:passes"), 8);
  EXPECT_EQ(AttributeOf<std::string>(beauty, "umbra:passRanges"),
            "0 1: [0,4) [8,12)");
}

// A product whose zones hold different passes reads back with the passes of
// each, and its header holds the fewest. The product is 40 × 20 pixels: 3 × 2
// image tiles of 16 × 16. The image tiles 0 to 2 hold the passes 0 to 3 and 6
// to 7, the image tiles 3 and 4 the passes 0 to 1, and the image tile 5 none.
// Its pixels hold 0 passes at least. Without the image tile 5, they hold 2.
TEST(CheckpointFileTest, AProductOfZonesReadsBackWithThePassesOfEach) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  contract::film::ZonePasses ranges(
      ZoneOf(0, 3), contract::film::PassRanges{Passes(0, 4), Passes(6, 8)});
  ranges.Add(ZoneOf(3, 5), contract::film::PassRanges{Passes(0, 2)});
  CheckpointProduct zoned{
      .file = "zoned.1001.exr",
      .resolution = {40, 20},
      .data_origin = {0, 0},
      .data_size = {40, 20},
      .samples_per_pixel = base::quantity::SampleCount(8),
      .ranges = ranges,
      .view = {},
      .samples = std::vector<float>(800, 2.0F),
      .vars = {VarOf("color", 4, 800, 0.5F)},
  };
  CheckpointFrame frame{
      .time_code = base::quantity::TimeCode(1001.0),
      .products = {zoned},
      .files = {},
  };

  ASSERT_TRUE(WriteCheckpoint(path, RunIdentity(), frame).has_value());
  const auto stored = ReadCheckpoint(path);

  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  ExpectSameFrame(stored->frame, frame);
  const auto parts = base::bridge::oiio::ReadMultipartExr(path);
  ASSERT_TRUE(parts.has_value()) << parts.error().message();
  EXPECT_EQ(AttributeOf<std::int32_t>(parts->front(), "umbra:passes"), 0);
  EXPECT_EQ(AttributeOf<std::string>(parts->front(), "umbra:passRanges"),
            "0 3: [0,4) [6,8)\n3 5: [0,2)");

  frame.products.front().ranges.Add(ZoneOf(5, 6),
                                    contract::film::PassRanges{Passes(0, 3)});
  ASSERT_TRUE(WriteCheckpoint(path, RunIdentity(), frame).has_value());
  EXPECT_EQ(LeastPassesOf(frame.products.front()).Value(), 2U);
  const auto whole = base::bridge::oiio::ReadMultipartExr(path);
  ASSERT_TRUE(whole.has_value()) << whole.error().message();
  EXPECT_EQ(AttributeOf<std::int32_t>(whole->front(), "umbra:passes"), 2);
}

// A checkpoint of the default time reads back with no time code.
TEST(CheckpointFileTest, ReadsBackTheDefaultTime) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  CheckpointFrame frame = AFrame();
  frame.time_code = std::nullopt;

  ASSERT_TRUE(WriteCheckpoint(path, RunIdentity(), frame).has_value());
  const auto stored = ReadCheckpoint(path);

  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  ExpectSameFrame(stored->frame, frame);
}

// A new checkpoint replaces the last one whole. The case writes a second
// checkpoint with fewer products and more passes, and reads only it back.
TEST(CheckpointFileTest, WritesOverTheLastCheckpoint) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  CheckpointFrame frame = AFrame();
  ASSERT_TRUE(WriteCheckpoint(path, RunIdentity(), frame).has_value());
  frame.products.pop_back();
  frame.products.front().ranges = InOneImageTile({Passes(0, 12)});

  ASSERT_TRUE(WriteCheckpoint(path, RunIdentity(), frame).has_value());
  const auto stored = ReadCheckpoint(path);

  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  ExpectSameFrame(stored->frame, frame);
}

// A frame with no product has nothing to keep, so writing it fails.
TEST(CheckpointFileTest, RefusesAFrameWithNoVar) {
  const ScratchDirectory scratch;
  const CheckpointFrame frame{
      .time_code = base::quantity::TimeCode(1.0), .products = {}, .files = {}};

  const auto written = WriteCheckpoint((scratch.path() / "checkpoint").string(),
                                       RunIdentity(), frame);

  ASSERT_FALSE(written.has_value());
  EXPECT_EQ(written.error().code(), ErrorCode::kInternal);
}

// Reading a checkpoint that does not exist fails with kNotFound.
TEST(CheckpointFileTest, ReadingNoFileFailsAsNotFound) {
  const ScratchDirectory scratch;

  const auto stored = ReadCheckpoint((scratch.path() / "checkpoint").string());

  ASSERT_FALSE(stored.has_value());
  EXPECT_EQ(stored.error().code(), ErrorCode::kNotFound);
}

// A truncated checkpoint is refused, wherever the cut falls.
TEST(CheckpointFileTest, RefusesATruncatedFile) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  ASSERT_TRUE(WriteCheckpoint(path, RunIdentity(), AFrame()).has_value());
  // A copy that stops halfway, or a full disk, leaves such a file. The cuts
  // fall near the end, in the middle, and within the headers.
  const std::uintmax_t bytes = std::filesystem::file_size(path);
  for (const std::uintmax_t kept :
       {bytes - 16, bytes / 2, std::uintmax_t{40}}) {
    std::filesystem::resize_file(path, kept);

    const auto stored = ReadCheckpoint(path);

    EXPECT_FALSE(stored.has_value()) << kept << " bytes";
  }
}

// A text file is not a checkpoint, and is refused.
TEST(CheckpointFileTest, RefusesAFileThatIsNotOpenExr) {
  const ScratchDirectory scratch;
  const std::filesystem::path path = scratch.path() / "checkpoint";
  std::ofstream(path) << "frame 1001, 4 of 16 passes\n";

  const auto stored = ReadCheckpoint(path.string());

  ASSERT_FALSE(stored.has_value());
  EXPECT_EQ(stored.error().code(), ErrorCode::kUnavailable);
}

// Another program's OpenEXR file lacks the run's identity, and is refused.
TEST(CheckpointFileTest, RefusesAnOpenExrFileOfAnotherProgram) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  const std::array<std::string_view, 1> channels = {"Y"};
  const std::vector<float> pixels(4, 0.5F);
  const std::array<base::bridge::oiio::ExrLayer, 1> layers = {{{
      .name = "luminance",
      .channels = channels,
      .format = base::bridge::oiio::ChannelFormat::kFloat,
      .pixels = pixels,
  }}};
  const std::array<base::bridge::oiio::ExrAttribute, 1> attributes = {
      {{.name = "owner", .value = "someone else"}},
  };
  const std::array<base::bridge::oiio::ExrPart, 1> parts = {{{
      .name = "luminance",
      .resolution = {2, 2},
      .data_origin = {0, 0},
      .data_size = {2, 2},
      .layers = layers,
      .attributes = attributes,
  }}};
  ASSERT_TRUE(base::bridge::oiio::WriteMultipartExr(path, parts).has_value());

  const auto stored = ReadCheckpoint(path);

  ASSERT_FALSE(stored.has_value());
  EXPECT_EQ(stored.error().code(), ErrorCode::kUnavailable);
  EXPECT_TRUE(stored.error().message().contains("identity of its run"))
      << stored.error().message();
}

// A checkpoint holds one frame in progress. umbra never writes a file whose
// parts are of two frames. Such a file is refused, rather than read as one
// frame with both frames' vars.
TEST(CheckpointFileTest, RefusesPartsOfTwoFrames) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  const std::array<std::string_view, 1> channels = {"R"};
  const std::vector<float> pixels(1, 0.5F);
  const std::array<base::bridge::oiio::ExrLayer, 1> layers = {{{
      .name = "depth",
      .channels = channels,
      .format = base::bridge::oiio::ChannelFormat::kFloat,
      .pixels = pixels,
  }}};
  // The attributes of a part of the frame at `time_code`, with the run's
  // identity.
  const auto attributes_of = [](base::quantity::TimeCode time_code) {
    return std::vector<base::bridge::oiio::ExrAttribute>{
        {.name = "umbra:frame", .value = time_code.Value()},
        {.name = "umbra:product", .value = 0},
        {.name = "umbra:var", .value = "depth"},
        {.name = "umbra:resolution", .value = "1 1"},
        {.name = "umbra:samplesPerPixel", .value = 4},
        {.name = "umbra:passes", .value = 2},
        {.name = "umbra:passRanges", .value = "0 1: [0,2)"},
        {.name = "umbra:version", .value = "1.4.0"},
        {.name = "umbra:commit", .value = "8bf805a"},
        {.name = "umbra:scene", .value = "/shots/shot010.usda"},
        {.name = "umbra:settings", .value = "/Render/final"},
        {.name = "umbra:layers", .value = ""},
        {.name = "umbra:files", .value = ""},
    };
  };
  const std::vector<base::bridge::oiio::ExrAttribute> first =
      attributes_of(base::quantity::TimeCode(1001.0));
  const std::vector<base::bridge::oiio::ExrAttribute> second =
      attributes_of(base::quantity::TimeCode(1002.0));
  const std::array<base::bridge::oiio::ExrPart, 2> parts = {{
      {.name = "0/depth",
       .resolution = {1, 1},
       .data_origin = {0, 0},
       .data_size = {1, 1},
       .layers = layers,
       .attributes = first},
      {.name = "next/0/depth",
       .resolution = {1, 1},
       .data_origin = {0, 0},
       .data_size = {1, 1},
       .layers = layers,
       .attributes = second},
  }};
  ASSERT_TRUE(base::bridge::oiio::WriteMultipartExr(path, parts).has_value());

  const auto stored = ReadCheckpoint(path);

  ASSERT_FALSE(stored.has_value());
  EXPECT_EQ(stored.error().code(), ErrorCode::kUnavailable);
  EXPECT_TRUE(stored.error().message().contains("next/0/depth"))
      << stored.error().message();
}

// Writes a checkpoint of one part at `path`. The part is of the product
// `product`. Its header gives the textures as the text `files`. It gives the
// color configuration as the text `color_config`, and the kind of device as the
// text `kind`, or leaves out the one that is none.
void WriteOnePart(const std::string& path, std::int32_t product,
                  std::string_view files,
                  std::optional<std::string_view> color_config,
                  std::optional<std::string_view> kind = "cpu") {
  const std::array<std::string_view, 1> channels = {"R"};
  const std::vector<float> pixels(1, 0.5F);
  const std::array<base::bridge::oiio::ExrLayer, 1> layers = {{{
      .name = "depth",
      .channels = channels,
      .format = base::bridge::oiio::ChannelFormat::kFloat,
      .pixels = pixels,
  }}};
  std::vector<base::bridge::oiio::ExrAttribute> attributes = {
      {.name = "umbra:product", .value = product},
      {.name = "umbra:var", .value = "depth"},
      {.name = "umbra:resolution", .value = "1 1"},
      {.name = "umbra:samplesPerPixel", .value = 4},
      {.name = "umbra:passRanges", .value = "0 1: [0,2)"},
      {.name = "umbra:version", .value = "1.4.0"},
      {.name = "umbra:scene", .value = "/shots/shot010.usda"},
      {.name = "umbra:settings", .value = "/Render/final"},
      {.name = "umbra:files", .value = files},
  };
  if (color_config.has_value()) {
    attributes.push_back({.name = "umbra:colorConfig", .value = *color_config});
  }
  if (kind.has_value()) {
    attributes.push_back({.name = "umbra:deviceKind", .value = *kind});
  }
  const std::array<base::bridge::oiio::ExrPart, 1> parts = {{{
      .name = "depth",
      .resolution = {1, 1},
      .data_origin = {0, 0},
      .data_size = {1, 1},
      .layers = layers,
      .attributes = attributes,
  }}};
  ASSERT_TRUE(base::bridge::oiio::WriteMultipartExr(path, parts).has_value());
}

// A color configuration as a checkpoint's header gives it.
constexpr std::string_view kColorConfig =
    "84983e441c3bd26ebaae4aa1f95129e5e54670f1  /configs/aces.ocio";

// A file holds no more products than parts. So a product's index beyond
// the parts is refused, rather than given room. The memory of two billion
// products is more than any machine has.
TEST(CheckpointFileTest, RefusesAProductBeyondItsParts) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  WriteOnePart(path, 0, "", kColorConfig);
  EXPECT_TRUE(ReadCheckpoint(path).has_value());

  for (const std::int32_t product : {1, 2'000'000'000}) {
    WriteOnePart(path, product, "", kColorConfig);

    const auto stored = ReadCheckpoint(path);

    ASSERT_FALSE(stored.has_value()) << product;
    EXPECT_EQ(stored.error().code(), ErrorCode::kUnavailable);
    EXPECT_TRUE(stored.error().message().contains("'depth'"))
        << stored.error().message();
  }
}

// A texture line must give the size, the time and the path. Lines that
// lack the size and time, or the time alone, are refused.
TEST(CheckpointFileTest, RefusesATextureWithoutItsSizeAndTime) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  for (const std::string_view files :
       {"/textures/wood.exr", "1048576 /textures/wood.exr"}) {
    WriteOnePart(path, 0, files, kColorConfig);

    const auto stored = ReadCheckpoint(path);

    ASSERT_FALSE(stored.has_value()) << files;
    EXPECT_EQ(stored.error().code(), ErrorCode::kUnavailable);
  }
}

// A checkpoint whose header names no color configuration is of another build.
// It still reads, so that the resume can be refused by naming that build.
TEST(CheckpointFileTest, ReadsACheckpointWithoutAColorConfiguration) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  WriteOnePart(path, 0, "", std::nullopt);

  const auto stored = ReadCheckpoint(path);

  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  EXPECT_EQ(stored->identity.build.version, "1.4.0");
  EXPECT_EQ(stored->identity.color_config, contract::provenance::ColorConfig());
}

// The text of a color configuration must give the digest before the source. A
// text of the source alone is refused.
TEST(CheckpointFileTest, RefusesAColorConfigurationWithoutItsDigest) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  WriteOnePart(path, 0, "", "/configs/aces.ocio");

  const auto stored = ReadCheckpoint(path);

  ASSERT_FALSE(stored.has_value());
  EXPECT_EQ(stored.error().code(), ErrorCode::kUnavailable);
}

// A checkpoint whose header does not say its kind of device is of another
// build. It still reads, without a kind.
TEST(CheckpointFileTest, ReadsACheckpointWithoutAKindOfDevice) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  WriteOnePart(path, 0, "", kColorConfig, std::nullopt);

  const auto stored = ReadCheckpoint(path);

  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  EXPECT_FALSE(stored->identity.kind.has_value());
}

// The kind of device is "cpu" or "gpu". Any other text is refused, and the
// error gives it.
TEST(CheckpointFileTest, RefusesAnUnknownKindOfDevice) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  WriteOnePart(path, 0, "", kColorConfig, "tpu");

  const auto stored = ReadCheckpoint(path);

  ASSERT_FALSE(stored.has_value());
  EXPECT_EQ(stored.error().code(), ErrorCode::kUnavailable);
  EXPECT_TRUE(stored.error().message().contains("'tpu'"))
      << stored.error().message();
}

// The kind of device reads back from the header alone. A checkpoint cut within
// its pixels still says its kind.
TEST(CheckpointFileTest, ReadsTheKindOfDeviceWithoutThePixels) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  for (const contract::metric::DeviceKind kind :
       {contract::metric::DeviceKind::kCpu,
        contract::metric::DeviceKind::kGpu}) {
    CheckpointIdentity identity = RunIdentity();
    identity.kind = kind;
    ASSERT_TRUE(WriteCheckpoint(path, identity, AFrame()).has_value());
    std::filesystem::resize_file(path, std::filesystem::file_size(path) - 16);

    const auto read = ReadCheckpointKind(path);

    ASSERT_TRUE(read.has_value()) << read.error().message();
    EXPECT_EQ(*read, kind);
  }
}

// A checkpoint of another build may not say its kind, and gives none. A file
// that is no checkpoint, or names an unknown kind, is an error.
TEST(CheckpointFileTest, ReadsNoKindOfDeviceWhereNoneCanBeTold) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint").string();
  WriteOnePart(path, 0, "", kColorConfig, std::nullopt);
  const auto silent = ReadCheckpointKind(path);
  ASSERT_TRUE(silent.has_value()) << silent.error().message();
  EXPECT_FALSE(silent->has_value());

  WriteOnePart(path, 0, "", kColorConfig, "tpu");
  const auto unknown = ReadCheckpointKind(path);
  ASSERT_FALSE(unknown.has_value());
  EXPECT_TRUE(unknown.error().message().contains("'tpu'"))
      << unknown.error().message();

  std::ofstream(path) << "frame 1001, 4 of 16 passes\n";
  const auto text = ReadCheckpointKind(path);
  ASSERT_FALSE(text.has_value());
  EXPECT_EQ(text.error().code(), ErrorCode::kUnavailable);
}

// The header of a checkpoint says how far each product of its frame is, without
// a pixel of it.
TEST(CheckpointFileTest, ReadsTheFrameWithoutThePixels) {
  const ScratchDirectory scratch;
  const std::string path = (scratch.path() / "checkpoint.1001").string();
  ASSERT_TRUE(WriteCheckpoint(path, RunIdentity(), AFrame()).has_value());

  const auto header = ReadCheckpointHeader(path);

  ASSERT_TRUE(header.has_value()) << header.error().message();
  ExpectSameIdentity(header->identity, RunIdentity());
  EXPECT_EQ(header->frame.time_code, base::quantity::TimeCode(1001.0));
  ASSERT_EQ(header->frame.products.size(), 3U);
  EXPECT_EQ(LeastPassesOf(header->frame.products.at(0)).Value(), 8U);
  EXPECT_EQ(LeastPassesOf(header->frame.products.at(1)).Value(), 8U);
  EXPECT_EQ(LeastPassesOf(header->frame.products.at(2)).Value(), 0U);
  EXPECT_TRUE(header->frame.products.at(0).samples.empty());
}

// RemoveCheckpoint removes the checkpoint and its temporary file, and keeps
// the frames beside them.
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
  // Removing a checkpoint that is not on disk succeeds. A run that ends
  // before its first checkpoint does that.
  EXPECT_TRUE(RemoveCheckpoint(path.string()).has_value());
}

// Every spelling of a scene's path gives one canonical path. The cases are
// a path with ".." and a path through a symlink.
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
}  // namespace umbra::coordinator::checkpoint
