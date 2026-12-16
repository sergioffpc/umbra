// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the encoding of a sequence of frames into a movie,
// include/umbra/movie/encode.h. The frames are small OpenEXR files written
// here, as umbra writes its products, with the attributes a frame of a
// sequence carries.
//
// ReadSequence is right when it orders the files by frame, takes the
// movie's rate from the stage's rate and the frames' spacing (24 time codes
// per second every second time code is 12 pictures per second, and NTSC's
// 24000/1001 stays exact), takes the picture from the display window and
// the pixel aspect ratio as a fraction, and when it refuses each way a set
// of files is not one sequence: no frames, a file that is no frame or
// cannot be read, a rate, a window or a pixel aspect ratio that differs from
// the first file's, an odd size, a missing layer, two files of one frame,
// frames off the grid, and frames missing, which it lists.
//
// Encode is right when the movie it writes holds one picture per frame,
// replaces its temporary file, and measures light where the frames have
// some and none where they are black; and when a frame that cannot be read
// or a movie that cannot be written fails it and leaves no file behind.

#include "umbra/movie/encode.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/ext/ffmpeg/ffmpeg.h"
#include "umbra/ext/ocio/ocio.h"
#include "umbra/ext/oiio/oiio.h"

namespace umbra::movie {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;
using ::umbra::ext::oiio::ExrRational;

// The layer the frames' color is in, as umbra names a product's.
constexpr std::string_view kLayer = "color";

// The R, G and B channels of kLayer.
constexpr std::array<std::string_view, 3> kChannels = {"R", "G", "B"};

// A stage's usual rate: 24 time codes per second.
constexpr ExrRational kFilm{.numerator = 24, .denominator = 1};

// A frame to write: where it lies in time and how it is framed, and the
// value of all its pixels.
struct FrameSpec {
  // Its time code, written as its frame attribute; none to write none.
  std::optional<double> time_code;
  // Its framesPerSecond attribute; none to write none.
  std::optional<ExrRational> rate = kFilm;
  // Its display window, from (0, 0).
  std::array<std::int32_t, 2> resolution = {8, 6};
  // Its data window, which may cover less than the display window.
  std::array<std::int32_t, 2> data_origin = {0, 0};
  std::array<std::int32_t, 2> data_size = {8, 6};
  // The width of a pixel over its height.
  float pixel_aspect_ratio = 1.0F;
  // The layer its channels are in.
  std::string_view layer = kLayer;
  // The value, in ACEScg, of every channel of every pixel.
  float value = 0.18F;
};

// Initializes the bridges the encoding goes through, once for the process.
const std::expected<void, Error>& InitializeOnce() {
  static const std::expected<void, Error> kInitialized =
      ext::oiio::Initialize()
          .and_then(ext::ocio::Initialize)
          .and_then(ext::ffmpeg::Initialize);
  return kInitialized;
}

// Tests that write frames and movies into a directory of their own, created
// empty under GoogleTest's temporary directory, named after the process and
// a count, and removed when the test ends.
class EncodeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto& initialized = InitializeOnce();
    ASSERT_TRUE(initialized.has_value()) << initialized.error().message();
    static std::atomic<int> count = 0;
    directory_ = std::filesystem::path(::testing::TempDir()) /
                 std::format("umbra_movie_{}_{}", ::getpid(), count++);
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
    std::filesystem::create_directories(directory_, error);
    ASSERT_EQ(error, std::error_code()) << error.message();
  }

  void TearDown() override {
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
  }

  // The path of `name` in the test's directory.
  [[nodiscard]] std::string PathOf(std::string_view name) const {
    return (directory_ / name).string();
  }

  // Writes `spec` into the file `name`, and returns its path. Its channels
  // are 32-bit floats, the format the pixels are given in: OpenImageIO
  // converts them to another on its own thread pool, whose queue lies in a
  // library ThreadSanitizer does not instrument, and the tsan preset would
  // report the pool's tasks as races. What Encode reads is the same.
  [[nodiscard]] std::string Write(std::string_view name,
                                  const FrameSpec& spec) const {
    const std::string file = PathOf(name);
    const std::vector<float> pixels(
        static_cast<std::size_t>(spec.data_size.at(0)) *
            static_cast<std::size_t>(spec.data_size.at(1)) * kChannels.size(),
        spec.value);
    const std::array<ext::oiio::ExrLayer, 1> layers = {{{
        .name = spec.layer,
        .channels = kChannels,
        .format = ext::oiio::ChannelFormat::kFloat,
        .pixels = pixels,
    }}};
    const auto written = ext::oiio::WriteExr({
        .file = file,
        .resolution = spec.resolution,
        .data_origin = spec.data_origin,
        .data_size = spec.data_size,
        .layers = layers,
        .world_to_camera = {},
        .world_to_ndc = {},
        .pixel_aspect_ratio = spec.pixel_aspect_ratio,
        .chromaticities = std::nullopt,
        .software = "umbra tests",
        .time_code = spec.time_code,
        .frames_per_second = spec.rate,
    });
    EXPECT_TRUE(written.has_value()) << written.error().message();
    return file;
  }

  // Writes one file per time code of `time_codes`, named after it, each as
  // `spec` says but for its time code, and returns their paths in that order.
  [[nodiscard]] std::vector<std::string> WriteFrames(
      const std::vector<double>& time_codes, FrameSpec spec = {}) const {
    std::vector<std::string> files;
    for (const double time_code : time_codes) {
      spec.time_code = time_code;
      files.push_back(Write(std::format("beauty.{}.exr", time_code), spec));
    }
    return files;
  }

  // Whether `name` is on disk in the test's directory: a movie written, or
  // a temporary file a failure left behind.
  [[nodiscard]] bool Holds(std::string_view name) const {
    return std::filesystem::exists(directory_ / name);
  }

 private:
  // Where the frames and movies are written, removed with the test.
  std::filesystem::path directory_;
};

// Expects `result` to have failed with `code`, its message holding `what`.
template <typename T>
void ExpectRefused(const std::expected<T, Error>& result, ErrorCode code,
                   std::string_view what) {
  ASSERT_FALSE(result.has_value()) << "expected an error holding " << what;
  EXPECT_EQ(result.error().code(), code) << result.error().message();
  EXPECT_TRUE(result.error().message().contains(what))
      << result.error().message();
}

TEST_F(EncodeTest, ReadsTheFramesInTheOrderOfTheirFrames) {
  const std::vector<std::string> files = WriteFrames({3.0, 1.0, 2.0});

  const auto sequence = ReadSequence(files, kLayer);

  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();
  const std::vector<std::string> ordered = {files.at(1), files.at(2),
                                            files.at(0)};
  EXPECT_EQ(sequence->files, ordered);
  EXPECT_EQ(sequence->layer, kLayer);
  EXPECT_EQ(sequence->frame_rate.numerator, 24);
  EXPECT_EQ(sequence->frame_rate.denominator, 1);
}

TEST_F(EncodeTest, PlaysFramesOfEverySecondTimeCodeAtHalfTheRate) {
  const auto sequence = ReadSequence(WriteFrames({1.0, 3.0, 5.0}), kLayer);

  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();
  EXPECT_EQ(sequence->frame_rate.numerator, 12);
  EXPECT_EQ(sequence->frame_rate.denominator, 1);
}

TEST_F(EncodeTest, KeepsAnNtscRateExact) {
  const FrameSpec ntsc{
      .time_code = std::nullopt,
      .rate = ExrRational{.numerator = 24000, .denominator = 1001},
  };

  const auto sequence = ReadSequence(WriteFrames({1.0, 2.0}, ntsc), kLayer);

  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();
  EXPECT_EQ(sequence->frame_rate.numerator, 24000);
  EXPECT_EQ(sequence->frame_rate.denominator, 1001);
}

TEST_F(EncodeTest, SpacesFractionalFramesByTheirStep) {
  const auto sequence = ReadSequence(WriteFrames({1.0, 1.5, 2.0}), kLayer);

  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();
  EXPECT_EQ(sequence->frame_rate.numerator, 48);
  EXPECT_EQ(sequence->frame_rate.denominator, 1);
}

TEST_F(EncodeTest, ReadsASingleFrameAtTheStagesRate) {
  const auto sequence = ReadSequence(WriteFrames({7.0}), kLayer);

  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();
  EXPECT_EQ(sequence->frame_rate.numerator, 24);
  EXPECT_EQ(sequence->frame_rate.denominator, 1);
}

TEST_F(EncodeTest, FramesThePictureByTheDisplayWindowAndItsAspect) {
  const FrameSpec anamorphic{
      .time_code = std::nullopt,
      .resolution = {10, 4},
      .data_origin = {2, 1},
      .data_size = {4, 2},
      .pixel_aspect_ratio = 2.0F,
  };

  const auto sequence =
      ReadSequence(WriteFrames({1.0, 2.0}, anamorphic), kLayer);

  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();
  EXPECT_EQ(sequence->origin, (std::array<std::int32_t, 2>{0, 0}));
  EXPECT_EQ(sequence->size, (std::array<std::int32_t, 2>{10, 4}));
  EXPECT_EQ(sequence->sample_aspect_ratio.numerator, 2);
  EXPECT_EQ(sequence->sample_aspect_ratio.denominator, 1);
}

TEST_F(EncodeTest, RefusesNoFrames) {
  ExpectRefused(ReadSequence({}, kLayer), ErrorCode::kInvalidArgument,
                "a movie needs frames");
}

TEST_F(EncodeTest, RefusesAFileThatCannotBeRead) {
  const std::vector<std::string> files = {PathOf("missing.exr")};

  const auto sequence = ReadSequence(files, kLayer);

  ASSERT_FALSE(sequence.has_value());
  EXPECT_EQ(sequence.error().code(), ErrorCode::kNotFound)
      << sequence.error().message();
}

TEST_F(EncodeTest, RefusesAFileWithNoFrame) {
  const std::vector<std::string> files = {Write("still.exr", {})};

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "has no frame attribute");
}

TEST_F(EncodeTest, RefusesAFileWithNoRate) {
  const std::vector<std::string> files = {
      Write("frame.exr", {.time_code = 1.0, .rate = std::nullopt})};

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "has no framesPerSecond attribute");
}

TEST_F(EncodeTest, RefusesFramesAtAnotherRate) {
  const std::vector<std::string> files = {
      Write("a.exr", {.time_code = 1.0}),
      Write("b.exr", {.time_code = 2.0,
                      .rate = ExrRational{.numerator = 25, .denominator = 1}}),
  };

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "is at 25/1 frames per second");
}

TEST_F(EncodeTest, RefusesFramesOfAnotherDisplayWindow) {
  const std::vector<std::string> files = {
      Write("a.exr", {.time_code = 1.0}),
      Write("b.exr",
            {.time_code = 2.0, .resolution = {10, 6}, .data_size = {10, 6}}),
  };

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "has a display window of 10×6");
}

TEST_F(EncodeTest, RefusesFramesOfAnotherPixelAspectRatio) {
  const std::vector<std::string> files = {
      Write("a.exr", {.time_code = 1.0}),
      Write("b.exr", {.time_code = 2.0, .pixel_aspect_ratio = 2.0F}),
  };

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "has a pixel aspect ratio of 2");
}

TEST_F(EncodeTest, RefusesAnOddWidthOrHeight) {
  const std::vector<std::string> files = {
      Write("odd.exr",
            {.time_code = 1.0, .resolution = {7, 6}, .data_size = {7, 6}}),
  };

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "must be even");
}

TEST_F(EncodeTest, RefusesAPixelAspectRatioNoMovieHolds) {
  const std::vector<std::string> files = {
      Write("odd.exr", {.time_code = 1.0, .pixel_aspect_ratio = 0.0001234567F}),
  };

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "which no movie holds");
}

TEST_F(EncodeTest, RefusesAFrameWithoutTheLayer) {
  const std::vector<std::string> files = {
      Write("a.exr", {.time_code = 1.0}),
      Write("b.exr", {.time_code = 2.0, .layer = "albedo"}),
  };

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "has no layer 'color'");
}

TEST_F(EncodeTest, RefusesTwoFilesOfOneFrame) {
  const std::vector<std::string> files = {
      Write("a.exr", {.time_code = 1.0}),
      Write("b.exr", {.time_code = 1.0}),
  };

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "holds frame 1, as");
}

TEST_F(EncodeTest, RefusesFramesOffTheGridOfTheirSpacing) {
  ExpectRefused(ReadSequence(WriteFrames({1.0, 3.0, 4.5}), kLayer),
                ErrorCode::kInvalidArgument, "are not evenly spaced");
}

TEST_F(EncodeTest, ListsTheFramesMissing) {
  ExpectRefused(ReadSequence(WriteFrames({1.0, 2.0, 5.0, 7.0}), kLayer),
                ErrorCode::kInvalidArgument,
                "the frames from 1 to 7, every 1, lack frames: 3, 4, 6");
}

TEST_F(EncodeTest, CountsTheMissingFramesBeyondThoseItLists) {
  ExpectRefused(ReadSequence(WriteFrames({1.0, 2.0, 30.0}), kLayer),
                ErrorCode::kInvalidArgument, "and 7 more");
}

TEST_F(EncodeTest, NamesASingleMissingFrame) {
  ExpectRefused(ReadSequence(WriteFrames({1.0, 2.0, 4.0}), kLayer),
                ErrorCode::kInvalidArgument, "lack frame: 3");
}

TEST_F(EncodeTest, WritesOnePicturePerFrame) {
  const auto sequence = ReadSequence(WriteFrames({1.0, 2.0, 3.0}), kLayer);
  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();

  const auto encoded = Encode(*sequence, PathOf("beauty.mp4"));

  ASSERT_TRUE(encoded.has_value()) << encoded.error().message();
  EXPECT_EQ(encoded->written.pictures, 3U);
  EXPECT_GT(encoded->written.bytes, 0U);
  EXPECT_TRUE(Holds("beauty.mp4"));
  EXPECT_FALSE(Holds("beauty.mp4.tmp"));
}

// The light levels follow the frames' light: frames of one gray everywhere
// have a MaxFALL equal to their MaxCLL, every pixel being the brightest,
// and frames four times as bright measure brighter, the view's tone curve
// being increasing.
TEST_F(EncodeTest, MeasuresTheLightOfTheFrames) {
  const auto grey = ReadSequence(WriteFrames({1.0, 2.0}), kLayer);
  ASSERT_TRUE(grey.has_value()) << grey.error().message();
  const auto dim = Encode(*grey, PathOf("grey.mp4"));
  ASSERT_TRUE(dim.has_value()) << dim.error().message();
  const auto bright_frames = ReadSequence(
      WriteFrames({3.0, 4.0}, {.time_code = std::nullopt, .value = 0.72F}),
      kLayer);
  ASSERT_TRUE(bright_frames.has_value()) << bright_frames.error().message();
  const auto bright = Encode(*bright_frames, PathOf("bright.mp4"));
  ASSERT_TRUE(bright.has_value()) << bright.error().message();

  const auto& levels = dim->light_level;
  EXPECT_GT(levels.max_content_light_level, 0);
  EXPECT_EQ(levels.max_frame_average_light_level,
            levels.max_content_light_level);
  EXPECT_GT(bright->light_level.max_content_light_level,
            levels.max_content_light_level);
}

TEST_F(EncodeTest, MeasuresNoLightInBlackFrames) {
  const auto sequence = ReadSequence(
      WriteFrames({1.0, 2.0}, {.time_code = std::nullopt, .value = 0.0F}),
      kLayer);
  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();

  const auto encoded = Encode(*sequence, PathOf("black.mp4"));

  ASSERT_TRUE(encoded.has_value()) << encoded.error().message();
  EXPECT_EQ(encoded->light_level.max_content_light_level, 0);
  EXPECT_EQ(encoded->light_level.max_frame_average_light_level, 0);
}

TEST_F(EncodeTest, EncodesADataWindowSmallerThanThePicture) {
  const FrameSpec cropped{
      .time_code = std::nullopt,
      .resolution = {8, 6},
      .data_origin = {2, 2},
      .data_size = {4, 2},
  };
  const auto sequence = ReadSequence(WriteFrames({1.0, 2.0}, cropped), kLayer);
  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();

  const auto encoded = Encode(*sequence, PathOf("cropped.mp4"));
  const auto full_sequence = ReadSequence(WriteFrames({3.0, 4.0}), kLayer);
  ASSERT_TRUE(full_sequence.has_value()) << full_sequence.error().message();
  const auto full = Encode(*full_sequence, PathOf("full.mp4"));

  // The data window covers a sixth of the picture and the rest is black:
  // the brightest pixel is as bright as a full frame's, the average less.
  ASSERT_TRUE(encoded.has_value()) << encoded.error().message();
  ASSERT_TRUE(full.has_value()) << full.error().message();
  EXPECT_EQ(encoded->written.pictures, 2U);
  EXPECT_EQ(encoded->light_level.max_content_light_level,
            full->light_level.max_content_light_level);
  EXPECT_LT(encoded->light_level.max_frame_average_light_level,
            full->light_level.max_frame_average_light_level);
}

TEST_F(EncodeTest, EncodesADataWindowOutsideThePictureAsBlack) {
  const FrameSpec outside{
      .time_code = std::nullopt,
      .resolution = {8, 6},
      .data_origin = {20, 20},
      .data_size = {4, 2},
  };
  const auto sequence = ReadSequence(WriteFrames({1.0, 2.0}, outside), kLayer);
  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();

  const auto encoded = Encode(*sequence, PathOf("outside.mp4"));

  ASSERT_TRUE(encoded.has_value()) << encoded.error().message();
  EXPECT_EQ(encoded->light_level.max_content_light_level, 0);
}

TEST_F(EncodeTest, FailsAndLeavesNoMovieWhenAFrameIsGone) {
  const std::vector<std::string> files = WriteFrames({1.0, 2.0});
  const auto sequence = ReadSequence(files, kLayer);
  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();
  std::filesystem::remove(files.back());

  const auto encoded = Encode(*sequence, PathOf("gone.mp4"));

  EXPECT_FALSE(encoded.has_value());
  EXPECT_FALSE(Holds("gone.mp4"));
  EXPECT_FALSE(Holds("gone.mp4.tmp"));
}

TEST_F(EncodeTest, FailsWhenTheMovieCannotBeWritten) {
  const auto sequence = ReadSequence(WriteFrames({1.0, 2.0}), kLayer);
  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();

  const auto encoded = Encode(*sequence, PathOf("no/such/directory/a.mp4"));

  ASSERT_FALSE(encoded.has_value());
  EXPECT_EQ(encoded.error().code(), ErrorCode::kUnavailable)
      << encoded.error().message();
}

}  // namespace
}  // namespace umbra::movie
