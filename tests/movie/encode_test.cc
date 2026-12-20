// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the encoding of a sequence of frames into a movie,
// include/umbra/movie/encode.h. The tests write small OpenEXR frames, as
// umbra writes its products. Each frame carries the attributes of a frame
// of a sequence.
//
// ReadSequence is right when it does the following:
// - It orders the files by frame.
// - It takes the movie's rate from the stage's rate and the frames' spacing.
//   Frames every second time code at 24 time codes per second play at 12
//   pictures per second. NTSC's 24000/1001 stays exact.
// - It takes the picture from the display window, and the pixel aspect
//   ratio as a fraction.
// - It refuses every set of files that is not one sequence. The tests cover
//   no frames, a file that is no frame, and a file that cannot be read.
//   They cover an odd size, a missing layer, and two files of one frame.
//   They cover frames off the grid, and missing frames, which it lists.
//   They cover a rate, a window or a pixel aspect ratio that differs from
//   the first file's.
//
// Encode is right when the movie it writes holds one picture per frame and
// replaces its temporary file. Encoding the same frames again writes the
// same bytes. Encode measures light where the frames have some, and none
// where they are black. A frame that cannot be read, or a movie that cannot
// be written, makes Encode fail. A failure leaves no file behind.
//
// The encoder's quality and speed are two small integers. They are right
// when neither passes for the other, nor a bare integer for either: the
// tests check it as the code compiles. A level outside libaom's range
// aborts.

#include "umbra/movie/encode.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <vector>

#include "umbra/base/bridge/ffmpeg/ffmpeg.h"
#include "umbra/base/bridge/ffmpeg/movie.h"
#include "umbra/base/bridge/ocio/ocio.h"
#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/rational.h"
#include "umbra/base/quantity/time_code.h"

namespace umbra::movie {
namespace {

using ::umbra::base::bridge::ffmpeg::Encoding;
using ::umbra::base::bridge::ffmpeg::Quality;
using ::umbra::base::bridge::ffmpeg::Speed;
using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::quantity::Rational;

// The layer the frames' color is in, as umbra names a product's.
constexpr std::string_view kLayer = "color";

// The R, G and B channels of kLayer.
constexpr std::array<std::string_view, 3> kChannels = {"R", "G", "B"};

// A stage's usual rate: 24 time codes per second.
constexpr Rational kFilm{24, 1};

// A frame to write. It says where the frame lies in time, how it is framed,
// and the value of all its pixels.
struct FrameSpec {
  // Its time code, written as its frame attribute. None writes no frame
  // attribute.
  std::optional<base::quantity::TimeCode> time_code;
  // Its framesPerSecond attribute. None writes no such attribute.
  std::optional<Rational> rate = kFilm;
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

// Initializes the bridges that the encoding goes through, once for the
// process.
const std::expected<void, Error>& InitializeOnce() {
  static const std::expected<void, Error> kInitialized =
      base::bridge::oiio::Initialize()
          .and_then(base::bridge::ocio::Initialize)
          .and_then(base::bridge::ffmpeg::Initialize);
  return kInitialized;
}

// Tests that write frames and movies into a directory of their own. SetUp
// creates the directory empty under GoogleTest's temporary directory. Its
// name holds the process id and a count. TearDown removes it.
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

  // Writes `spec` into the file `name`, and returns its path. The channels
  // are 32-bit floats, the format the pixels come in. OpenImageIO converts
  // any other format on its own thread pool. ThreadSanitizer does not
  // instrument the library that holds the pool's queue. The tsan preset
  // would then report the pool's tasks as races. Encode reads the same
  // pixels either way.
  [[nodiscard]] std::string Write(std::string_view name,
                                  const FrameSpec& spec) const {
    const std::string file = PathOf(name);
    const std::vector<float> pixels(
        static_cast<std::size_t>(spec.data_size.at(0)) *
            static_cast<std::size_t>(spec.data_size.at(1)) * kChannels.size(),
        spec.value);
    const std::array<base::bridge::oiio::ExrLayer, 1> layers = {{{
        .name = spec.layer,
        .channels = kChannels,
        .format = base::bridge::oiio::ChannelFormat::kFloat,
        .pixels = pixels,
    }}};
    const auto written = base::bridge::oiio::WriteExr({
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

  // Writes one file per time code of `time_codes`, named after the time
  // code. Each file is as `spec` says, but for its time code. Returns the
  // paths in the order of `time_codes`.
  [[nodiscard]] std::vector<std::string> WriteFrames(
      const std::vector<double>& time_codes, FrameSpec spec = {}) const {
    std::vector<std::string> files;
    for (const double time_code : time_codes) {
      spec.time_code = base::quantity::TimeCode(time_code);
      files.push_back(Write(std::format("beauty.{}.exr", time_code), spec));
    }
    return files;
  }

  // Whether `name` is on disk in the test's directory. It may be a movie
  // written, or a temporary file that a failure left behind.
  [[nodiscard]] bool Holds(std::string_view name) const {
    return std::filesystem::exists(directory_ / name);
  }

 private:
  // The directory the test writes frames and movies into, removed with the
  // test.
  std::filesystem::path directory_;
};

// The bytes of `file`, which is on disk.
std::string BytesOf(const std::string& file) {
  std::ifstream stream(file, std::ios::binary);
  return {std::istreambuf_iterator<char>(stream),
          std::istreambuf_iterator<char>()};
}

// Whether an Encoding takes a `Q` as its quality and an `S` as its speed.
template <typename Q, typename S>
concept MakesAnEncoding = requires(Q quality, S speed) {
  Encoding{.quality = quality, .speed = speed, .threads = 1};
};

// Expects `result` to have failed with `code`, with a message that holds
// `what`.
template <typename T>
void ExpectRefused(const std::expected<T, Error>& result, ErrorCode code,
                   std::string_view what) {
  ASSERT_FALSE(result.has_value()) << "expected an error holding " << what;
  EXPECT_EQ(result.error().code(), code) << result.error().message();
  EXPECT_TRUE(result.error().message().contains(what))
      << result.error().message();
}

// ReadSequence orders the files by frame, whatever order they come in.
// Frames 3, 1 and 2 come out as 1, 2 and 3, at the stage's 24 per second.
TEST_F(EncodeTest, ReadsTheFramesInTheOrderOfTheirFrames) {
  const std::vector<std::string> files = WriteFrames({3.0, 1.0, 2.0});

  const auto sequence = ReadSequence(files, kLayer);

  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();
  const std::vector<std::string> ordered = {files.at(1), files.at(2),
                                            files.at(0)};
  EXPECT_EQ(sequence->files, ordered);
  EXPECT_EQ(sequence->layer, kLayer);
  EXPECT_EQ(sequence->frame_rate.Numerator(), 24);
  EXPECT_EQ(sequence->frame_rate.Denominator(), 1);
}

// The movie's rate is the stage's rate over the spacing. Frames 1, 3 and 5
// at 24 time codes per second play at 12 pictures per second.
TEST_F(EncodeTest, PlaysFramesOfEverySecondTimeCodeAtHalfTheRate) {
  const auto sequence = ReadSequence(WriteFrames({1.0, 3.0, 5.0}), kLayer);

  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();
  EXPECT_EQ(sequence->frame_rate.Numerator(), 12);
  EXPECT_EQ(sequence->frame_rate.Denominator(), 1);
}

// The movie's rate is an exact fraction. A stage at NTSC's 24000/1001
// gives a movie at 24000/1001.
TEST_F(EncodeTest, KeepsAnNtscRateExact) {
  const FrameSpec ntsc{
      .time_code = std::nullopt,
      .rate = Rational(24000, 1001),
  };

  const auto sequence = ReadSequence(WriteFrames({1.0, 2.0}, ntsc), kLayer);

  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();
  EXPECT_EQ(sequence->frame_rate.Numerator(), 24000);
  EXPECT_EQ(sequence->frame_rate.Denominator(), 1001);
}

// A spacing below one time code raises the rate. Frames 1, 1.5 and 2 at 24
// time codes per second play at 48 pictures per second.
TEST_F(EncodeTest, SpacesFractionalFramesByTheirStep) {
  const auto sequence = ReadSequence(WriteFrames({1.0, 1.5, 2.0}), kLayer);

  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();
  EXPECT_EQ(sequence->frame_rate.Numerator(), 48);
  EXPECT_EQ(sequence->frame_rate.Denominator(), 1);
}

// A single frame has a spacing of one time code. Frame 7 alone plays at the
// stage's 24 per second.
TEST_F(EncodeTest, ReadsASingleFrameAtTheStagesRate) {
  const auto sequence = ReadSequence(WriteFrames({7.0}), kLayer);

  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();
  EXPECT_EQ(sequence->frame_rate.Numerator(), 24);
  EXPECT_EQ(sequence->frame_rate.Denominator(), 1);
}

// The picture is the display window, and its aspect is the pixel aspect
// ratio. A 10 × 4 display window with a smaller data window and pixels
// twice as wide gives a 10 × 4 picture with a sample aspect ratio of 2/1.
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
  EXPECT_EQ(sequence->sample_aspect_ratio.Numerator(), 2);
  EXPECT_EQ(sequence->sample_aspect_ratio.Denominator(), 1);
}

// A movie needs at least one frame. An empty list of files fails.
TEST_F(EncodeTest, RefusesNoFrames) {
  ExpectRefused(ReadSequence({}, kLayer), ErrorCode::kInvalidArgument,
                "a movie needs frames");
}

// A file that does not exist fails ReadSequence with kNotFound.
TEST_F(EncodeTest, RefusesAFileThatCannotBeRead) {
  const std::vector<std::string> files = {PathOf("missing.exr")};

  const auto sequence = ReadSequence(files, kLayer);

  ASSERT_FALSE(sequence.has_value());
  EXPECT_EQ(sequence.error().code(), ErrorCode::kNotFound)
      << sequence.error().message();
}

// Every file must have a frame attribute. A still image with none fails.
TEST_F(EncodeTest, RefusesAFileWithNoFrame) {
  const std::vector<std::string> files = {Write("still.exr", {})};

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "has no frame attribute");
}

// Every file must have a framesPerSecond attribute. A frame with none
// fails.
TEST_F(EncodeTest, RefusesAFileWithNoRate) {
  const std::vector<std::string> files = {Write(
      "frame.exr",
      {.time_code = base::quantity::TimeCode(1.0), .rate = std::nullopt})};

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "has no framesPerSecond attribute");
}

// Every file must share the first file's rate. A frame at 25 per second
// after one at 24 fails.
TEST_F(EncodeTest, RefusesFramesAtAnotherRate) {
  const std::vector<std::string> files = {
      Write("a.exr", {.time_code = base::quantity::TimeCode(1.0)}),
      Write("b.exr", {.time_code = base::quantity::TimeCode(2.0),
                      .rate = Rational(25, 1)}),
  };

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "is at 25/1 frames per second");
}

// Every file must share the first file's display window. A 10 × 6 frame
// after an 8 × 6 one fails.
TEST_F(EncodeTest, RefusesFramesOfAnotherDisplayWindow) {
  const std::vector<std::string> files = {
      Write("a.exr", {.time_code = base::quantity::TimeCode(1.0)}),
      Write("b.exr", {.time_code = base::quantity::TimeCode(2.0),
                      .resolution = {10, 6},
                      .data_size = {10, 6}}),
  };

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "has a display window of 10×6");
}

// Every file must share the first file's pixel aspect ratio. A frame of
// ratio 2 after one of ratio 1 fails.
TEST_F(EncodeTest, RefusesFramesOfAnotherPixelAspectRatio) {
  const std::vector<std::string> files = {
      Write("a.exr", {.time_code = base::quantity::TimeCode(1.0)}),
      Write("b.exr", {.time_code = base::quantity::TimeCode(2.0),
                      .pixel_aspect_ratio = 2.0F}),
  };

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "has a pixel aspect ratio of 2");
}

// 4:2:0 needs an even width and height. A 7 × 6 frame fails.
TEST_F(EncodeTest, RefusesAnOddWidthOrHeight) {
  const std::vector<std::string> files = {
      Write("odd.exr", {.time_code = base::quantity::TimeCode(1.0),
                        .resolution = {7, 6},
                        .data_size = {7, 6}}),
  };

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "must be even");
}

// The pixel aspect ratio must be a fraction a movie holds. A ratio of
// 0.0001234567 has no close fraction with a denominator of at most 1000,
// and fails.
TEST_F(EncodeTest, RefusesAPixelAspectRatioNoMovieHolds) {
  const std::vector<std::string> files = {
      Write("odd.exr", {.time_code = base::quantity::TimeCode(1.0),
                        .pixel_aspect_ratio = 0.0001234567F}),
  };

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "which no movie holds");
}

// Every file must have the layer the movie shows. A frame whose only layer
// is albedo fails.
TEST_F(EncodeTest, RefusesAFrameWithoutTheLayer) {
  const std::vector<std::string> files = {
      Write("a.exr", {.time_code = base::quantity::TimeCode(1.0)}),
      Write("b.exr",
            {.time_code = base::quantity::TimeCode(2.0), .layer = "albedo"}),
  };

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "has no layer 'color'");
}

// Every frame must be distinct. Two files of frame 1 fail.
TEST_F(EncodeTest, RefusesTwoFilesOfOneFrame) {
  const std::vector<std::string> files = {
      Write("a.exr", {.time_code = base::quantity::TimeCode(1.0)}),
      Write("b.exr", {.time_code = base::quantity::TimeCode(1.0)}),
  };

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "holds frame 1, as");
}

// Every frame must lie a whole number of spacings after the first. Frames
// 1, 3 and 4.5 have a spacing of 1.5, and frame 3 lies off that grid.
TEST_F(EncodeTest, RefusesFramesOffTheGridOfTheirSpacing) {
  ExpectRefused(ReadSequence(WriteFrames({1.0, 3.0, 4.5}), kLayer),
                ErrorCode::kInvalidArgument, "are not evenly spaced");
}

// The error lists the missing frames. Frames 1, 2, 5 and 7 lack frames 3,
// 4 and 6.
TEST_F(EncodeTest, ListsTheFramesMissing) {
  ExpectRefused(ReadSequence(WriteFrames({1.0, 2.0, 5.0, 7.0}), kLayer),
                ErrorCode::kInvalidArgument,
                "the frames from 1 to 7, every 1, lack frames: 3, 4, 6");
}

// The error lists at most kMissingListed missing frames, and counts the
// rest. Frames 1, 2 and 30 lack 27 frames: the error lists 20 and counts 7
// more.
TEST_F(EncodeTest, CountsTheMissingFramesBeyondThoseItLists) {
  ExpectRefused(ReadSequence(WriteFrames({1.0, 2.0, 30.0}), kLayer),
                ErrorCode::kInvalidArgument, "and 7 more");
}

// The error names a single missing frame in the singular. Frames 1, 2 and 4
// lack frame 3.
TEST_F(EncodeTest, NamesASingleMissingFrame) {
  ExpectRefused(ReadSequence(WriteFrames({1.0, 2.0, 4.0}), kLayer),
                ErrorCode::kInvalidArgument, "lack frame: 3");
}

// The movie holds one picture per frame, and replaces its temporary file.
// Three frames give a movie of three pictures, and no .tmp file remains.
TEST_F(EncodeTest, WritesOnePicturePerFrame) {
  const auto sequence = ReadSequence(WriteFrames({1.0, 2.0, 3.0}), kLayer);
  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();

  const auto encoded = Encode(*sequence, PathOf("beauty.mp4"));

  ASSERT_TRUE(encoded.has_value()) << encoded.error().message();
  EXPECT_EQ(encoded->written.pictures, 3U);
  EXPECT_GT(encoded->written.bytes, base::quantity::Bytes());
  EXPECT_TRUE(Holds("beauty.mp4"));
  EXPECT_FALSE(Holds("beauty.mp4.tmp"));
}

// The same frames encode into the same bytes. Two movies of one sequence,
// encoded one after the other, hold the same bytes.
TEST_F(EncodeTest, WritesTheSameBytesForTheSameFrames) {
  const auto sequence = ReadSequence(WriteFrames({1.0, 2.0, 3.0}), kLayer);
  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();

  const auto first = Encode(*sequence, PathOf("first.mp4"));
  const auto second = Encode(*sequence, PathOf("second.mp4"));

  ASSERT_TRUE(first.has_value()) << first.error().message();
  ASSERT_TRUE(second.has_value()) << second.error().message();
  const std::string bytes = BytesOf(PathOf("first.mp4"));
  EXPECT_EQ(base::quantity::Bytes(bytes.size()), first->written.bytes);
  EXPECT_TRUE(bytes == BytesOf(PathOf("second.mp4")));
}

// The light levels follow the frames' light. Frames of one gray everywhere
// have a MaxFALL equal to their MaxCLL, since every pixel is the brightest.
// Frames four times as bright measure brighter, since the view's tone curve
// is increasing.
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
  EXPECT_GT(levels.max_content_light_level,
            base::quantity::Nits<std::uint16_t>());
  EXPECT_EQ(levels.max_frame_average_light_level,
            levels.max_content_light_level);
  EXPECT_GT(bright->light_level.max_content_light_level,
            levels.max_content_light_level);
}

// Black frames measure no light. Frames whose every pixel is 0 give a
// MaxCLL and a MaxFALL of 0.
TEST_F(EncodeTest, MeasuresNoLightInBlackFrames) {
  const auto sequence = ReadSequence(
      WriteFrames({1.0, 2.0}, {.time_code = std::nullopt, .value = 0.0F}),
      kLayer);
  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();

  const auto encoded = Encode(*sequence, PathOf("black.mp4"));

  ASSERT_TRUE(encoded.has_value()) << encoded.error().message();
  EXPECT_EQ(encoded->light_level.max_content_light_level,
            base::quantity::Nits<std::uint16_t>());
  EXPECT_EQ(encoded->light_level.max_frame_average_light_level,
            base::quantity::Nits<std::uint16_t>());
}

// The display window outside the data window is black. A data window of a
// sixth of the picture gives the same MaxCLL as a full frame, and a lower
// MaxFALL.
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

  // The data window covers a sixth of the picture, and the rest is black.
  // The brightest pixel matches a full frame's, and the average is lower.
  ASSERT_TRUE(encoded.has_value()) << encoded.error().message();
  ASSERT_TRUE(full.has_value()) << full.error().message();
  EXPECT_EQ(encoded->written.pictures, 2U);
  EXPECT_EQ(encoded->light_level.max_content_light_level,
            full->light_level.max_content_light_level);
  EXPECT_LT(encoded->light_level.max_frame_average_light_level,
            full->light_level.max_frame_average_light_level);
}

// A data window wholly outside the display window gives a black picture.
// Its MaxCLL is 0.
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
  EXPECT_EQ(encoded->light_level.max_content_light_level,
            base::quantity::Nits<std::uint16_t>());
}

// A failure leaves no file behind. A frame removed after ReadSequence makes
// Encode fail, with neither the movie nor its .tmp file on disk.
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

// A movie that cannot be written fails with kUnavailable. A movie in a
// directory that does not exist fails.
TEST_F(EncodeTest, FailsWhenTheMovieCannotBeWritten) {
  const auto sequence = ReadSequence(WriteFrames({1.0, 2.0}), kLayer);
  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();

  const auto encoded = Encode(*sequence, PathOf("no/such/directory/a.mp4"));

  ASSERT_FALSE(encoded.has_value());
  EXPECT_EQ(encoded.error().code(), ErrorCode::kUnavailable)
      << encoded.error().message();
}

// The quality and the speed are two types, and neither is an integer. So
// an encoding whose quality and speed are swapped does not compile, nor
// does one made of bare integers. The checks run as this file compiles.
TEST(EncodingTest, TakesNoSpeedForItsQualityAndNoQualityForItsSpeed) {
  static_assert(MakesAnEncoding<Quality, Speed>);
  static_assert(!MakesAnEncoding<Speed, Quality>);
  static_assert(!MakesAnEncoding<std::int32_t, std::int32_t>);
  static_assert(!std::is_convertible_v<Speed, Quality>);
  static_assert(!std::is_convertible_v<Quality, Speed>);
  static_assert(!std::is_constructible_v<Quality, Speed>);
  static_assert(!std::is_constructible_v<Speed, Quality>);
  static_assert(!std::is_convertible_v<std::int32_t, Quality>);
  static_assert(!std::is_convertible_v<std::int32_t, Speed>);
  static_assert(!std::is_convertible_v<Quality, std::int32_t>);
  static_assert(!std::is_convertible_v<Speed, std::int32_t>);
}

// umbra encodes at libaom's cq-level 20 and cpu-used 6. Each gives its
// level back, and a default one is 0.
TEST(EncodingTest, HoldsTheLevelsUmbraEncodesAt) {
  static_assert(kQuality.Level() == 20);
  static_assert(kSpeed.Level() == 6);
  static_assert(Quality().Level() == 0);
  static_assert(Speed().Level() == 0);
  static_assert(Quality(63) == Quality(Quality::kMaxLevel));
  static_assert(Speed(8) == Speed(Speed::kMaxLevel));
}

// libaom's cq-level lies within [0, 63], and its cpu-used within [0, 8]. A
// level outside its range aborts, in every build. So a speed's level never
// makes a quality by mistake unnoticed: 64 is no quality, and 9 no speed.
TEST(EncodingDeathTest, AbortsOnALevelOutsideItsRange) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(static_cast<void>(Quality(64)),
               "fatal: invariant broken: .*cq-level");
  EXPECT_DEATH(static_cast<void>(Quality(-1)), "invariant broken");
  EXPECT_DEATH(static_cast<void>(Speed(9)),
               "fatal: invariant broken: .*cpu-used");
  EXPECT_DEATH(static_cast<void>(Speed(-1)), "invariant broken");
}

}  // namespace
}  // namespace umbra::movie
