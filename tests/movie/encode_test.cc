// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how the frames of a render become a movie,
// include/umbra/movie/encode.h. Each test writes small OpenEXR files into a
// directory of its own, with the attributes that umbra writes into the files of
// a render.
//
// ReadSequence is right when it does the following:
// - It orders the files by frame, whatever order they come in.
// - It finds how fast the movie plays. Files at every second time code, at 24
//   time codes per second, play at 12 pictures per second. The rate 24000/1001
//   stays an exact fraction.
// - It takes the display window as the picture, and the pixel aspect ratio as a
//   fraction.
// - It refuses files that do not make one sequence, and says why:
//   - there is no file, or a file cannot be read;
//   - a file has no frame, no rate, or not the layer to show;
//   - the layer to show lacks one of the channels R, G and B;
//   - a file has an odd width, or a pixel aspect ratio that no movie holds;
//   - a file differs from the first in its rate, its display window or its
//     pixel aspect ratio;
//   - two files hold the same frame, a frame lies between two places of the
//     sequence, or frames are missing.
//
// Encode is right when it does the following:
// - It writes one picture per frame, and leaves no temporary file.
// - It stops once a stop is requested, leaves no temporary file, and leaves a
//   movie that is there as it was. A complete movie replaces it.
// - It writes the same bytes when it encodes the same frames again.
// - It measures more light on brighter frames, and none on black ones.
// - It shows black where a frame has no pixels.
// - It fails, and leaves no file, when a frame has gone. It also fails when the
//   movie cannot be written.
//
// The last tests are of the encoder's quality and speed
// (include/umbra/base/bridge/ffmpeg/movie.h). Both are small whole numbers, and
// easy to swap by mistake. They are right when the compiler refuses one in the
// place of the other, and a bare integer in the place of either. A level
// outside libaom's range stops the program.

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
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <variant>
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

// The rate of a film: 24 time codes per second.
constexpr Rational kFilm{24, 1};

// What to write into a frame's file. All its pixels have the same value.
struct FrameSpec {
  // Its time code, written as its frame attribute. The file has no such
  // attribute when this is none.
  std::optional<base::quantity::TimeCode> time_code;
  // Its framesPerSecond attribute. The file has no such attribute when this is
  // none.
  std::optional<Rational> rate = kFilm;
  // The width and height of its display window, the whole image, whose top left
  // pixel is (0, 0).
  std::array<std::int32_t, 2> resolution = {8, 6};
  // Its data window, the pixels that the file holds: the top left one, and the
  // width and height.
  std::array<std::int32_t, 2> data_origin = {0, 0};
  std::array<std::int32_t, 2> data_size = {8, 6};
  // The width of a pixel over its height.
  float pixel_aspect_ratio = 1.0F;
  // The layer its channels are in.
  std::string_view layer = kLayer;
  // The channels of that layer.
  std::span<const std::string_view> channels = kChannels;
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
// creates the directory, empty, under GoogleTest's temporary directory. Its
// name holds the process id and a count, so no two tests share one. TearDown
// removes it.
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

  // Writes the frame `spec` into the file `name`, and returns its path.
  //
  // The channels are 32-bit floats, as the pixels are in memory, and not the
  // 16-bit ones that a render may write. OpenImageIO would convert those on
  // threads of its own. ThreadSanitizer, the tool that finds data races in the
  // tsan preset, cannot see into the library that hands the threads their work,
  // and would report races that are none. Encode reads the same pixels either
  // way.
  [[nodiscard]] std::string Write(std::string_view name,
                                  const FrameSpec& spec) const {
    const std::string file = PathOf(name);
    const std::vector<float> pixels(
        static_cast<std::size_t>(spec.data_size.at(0)) *
            static_cast<std::size_t>(spec.data_size.at(1)) *
            spec.channels.size(),
        spec.value);
    const std::array<base::bridge::oiio::ExrLayer, 1> layers = {{{
        .name = spec.layer,
        .channels = spec.channels,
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
        .attributes = {},
    });
    EXPECT_TRUE(written.has_value()) << written.error().message();
    return file;
  }

  // Writes one file for each of `time_codes`, named after it. The files are as
  // `spec` says, but for their time codes. Returns the paths in the order of
  // `time_codes`.
  [[nodiscard]] std::vector<std::string> WriteFrames(
      const std::vector<double>& time_codes, FrameSpec spec = {}) const {
    std::vector<std::string> files;
    for (const double time_code : time_codes) {
      spec.time_code = base::quantity::TimeCode(time_code);
      files.push_back(Write(std::format("beauty.{}.exr", time_code), spec));
    }
    return files;
  }

  // Whether the test's directory holds a file `name`: a movie, or a temporary
  // file that was left behind.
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

// Whether the compiler accepts an Encoding with a `Q` as its quality and an `S`
// as its speed.
template <typename Q, typename S>
concept MakesAnEncoding = requires(Q quality, S speed) {
  Encoding{.quality = quality, .speed = speed, .threads = 1};
};

// Expects `result` to be an error of the kind `code`, whose message holds the
// text `what`.
template <typename T>
void ExpectRefused(const std::expected<T, Error>& result, ErrorCode code,
                   std::string_view what) {
  ASSERT_FALSE(result.has_value()) << "expected an error holding " << what;
  EXPECT_EQ(result.error().code(), code) << result.error().message();
  EXPECT_TRUE(result.error().message().contains(what))
      << result.error().message();
}

// ReadSequence orders the files by frame, whatever order they come in.
// Frames 3, 1 and 2 come out as 1, 2 and 3, at the stage's 24 per second, and
// the sequence runs from frame 1 to frame 3.
TEST_F(EncodeTest, ReadsTheFramesInTheOrderOfTheirFrames) {
  const std::vector<std::string> files = WriteFrames({3.0, 1.0, 2.0});

  const auto sequence = ReadSequence(files, kLayer);

  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();
  const std::vector<std::string> ordered = {files.at(1), files.at(2),
                                            files.at(0)};
  EXPECT_EQ(sequence->files, ordered);
  EXPECT_EQ(sequence->layer, kLayer);
  EXPECT_EQ(sequence->first, base::quantity::TimeCode(1.0));
  EXPECT_EQ(sequence->last, base::quantity::TimeCode(3.0));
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

// The movie's rate is an exact fraction. The television standard NTSC has a
// rate of 24000/1001, whose decimals never end. A stage at that rate gives a
// movie at 24000/1001.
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

// Frames less than one time code apart play faster than the stage's rate.
// Frames 1, 1.5 and 2 at 24 time codes per second play at 48 pictures per
// second.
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

// The picture is the whole display window, and its pixels keep their shape. The
// frames have a display window of 10 × 4, a data window of 4 × 2 inside it, and
// pixels twice as wide as they are high. The picture is 10 × 4, with a sample
// aspect ratio of 2/1.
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

// The width and the height must be even, since a movie keeps one color for each
// block of 2 × 2 pixels. A 7 × 6 frame fails.
TEST_F(EncodeTest, RefusesAnOddWidthOrHeight) {
  const std::vector<std::string> files = {
      Write("odd.exr", {.time_code = base::quantity::TimeCode(1.0),
                        .resolution = {7, 6},
                        .data_size = {7, 6}}),
  };

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "must be even");
}

// The pixel aspect ratio must be close to a fraction with a denominator of at
// most 1000. The least such fraction above 0 is 1/1000, far above 0.0001234567,
// so a frame of that ratio fails.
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

// The layer must have the channels R, G and B in every file, since they are
// what the movie shows. The layer depth of frame 2 has the one channel Z, so
// the error names that file, the layer, and all three channels.
TEST_F(EncodeTest, RefusesALayerWithoutColorChannels) {
  constexpr std::array<std::string_view, 1> kDepth = {"Z"};
  const std::vector<std::string> files = {
      Write("a.exr",
            {.time_code = base::quantity::TimeCode(1.0), .layer = "depth"}),
      Write("b.exr", {.time_code = base::quantity::TimeCode(2.0),
                      .layer = "depth",
                      .channels = kDepth}),
  };

  ExpectRefused(
      ReadSequence(files, "depth"), ErrorCode::kInvalidArgument,
      std::format("'{}' has a layer 'depth' without the channels: R, G, B",
                  files.at(1)));
}

// The error names only the channels that the layer lacks. A layer with R and G
// lacks B.
TEST_F(EncodeTest, NamesTheOneColorChannelALayerLacks) {
  constexpr std::array<std::string_view, 2> kRedAndGreen = {"R", "G"};
  const std::vector<std::string> files = {
      Write("a.exr", {.time_code = base::quantity::TimeCode(1.0),
                      .channels = kRedAndGreen}),
  };

  ExpectRefused(ReadSequence(files, kLayer), ErrorCode::kInvalidArgument,
                "has a layer 'color' without the channel: B");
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

// Every frame must lie a whole number of spacings after the first. The least
// gap of frames 1, 3 and 4.5 is 1.5. The next frame after 1 would then be 2.5,
// and not 3, so they fail.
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

// The movie holds one picture per frame, and no temporary file is left. Three
// frames give a movie of three pictures, and there is no .tmp file.
TEST_F(EncodeTest, WritesOnePicturePerFrame) {
  const auto sequence = ReadSequence(WriteFrames({1.0, 2.0, 3.0}), kLayer);
  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();

  const auto encoded = Encode(*sequence, PathOf("beauty.mp4"));

  ASSERT_TRUE(encoded.has_value()) << encoded.error().message();
  ASSERT_TRUE(std::holds_alternative<Encoded>(*encoded));
  EXPECT_EQ(std::get<Encoded>(*encoded).written.pictures, 3U);
  EXPECT_GT(std::get<Encoded>(*encoded).written.bytes, base::quantity::Bytes());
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
  ASSERT_TRUE(std::holds_alternative<Encoded>(*first));
  ASSERT_TRUE(second.has_value()) << second.error().message();
  ASSERT_TRUE(std::holds_alternative<Encoded>(*second));
  const std::string bytes = BytesOf(PathOf("first.mp4"));
  EXPECT_EQ(base::quantity::Bytes(bytes.size()),
            std::get<Encoded>(*first).written.bytes);
  EXPECT_TRUE(bytes == BytesOf(PathOf("second.mp4")));
}

// The light levels follow the light of the frames. In a frame that is the same
// gray everywhere, the mean of the pixels is as bright as the brightest one, so
// MaxFALL equals MaxCLL. Frames with four times the light give a greater
// MaxCLL, since tone mapping keeps the brighter of two lights the brighter.
TEST_F(EncodeTest, MeasuresTheLightOfTheFrames) {
  const auto grey = ReadSequence(WriteFrames({1.0, 2.0}), kLayer);
  ASSERT_TRUE(grey.has_value()) << grey.error().message();
  const auto dim = Encode(*grey, PathOf("grey.mp4"));
  ASSERT_TRUE(dim.has_value()) << dim.error().message();
  ASSERT_TRUE(std::holds_alternative<Encoded>(*dim));
  const auto bright_frames = ReadSequence(
      WriteFrames({3.0, 4.0}, {.time_code = std::nullopt, .value = 0.72F}),
      kLayer);
  ASSERT_TRUE(bright_frames.has_value()) << bright_frames.error().message();
  const auto bright = Encode(*bright_frames, PathOf("bright.mp4"));
  ASSERT_TRUE(bright.has_value()) << bright.error().message();
  ASSERT_TRUE(std::holds_alternative<Encoded>(*bright));

  const auto& levels = std::get<Encoded>(*dim).light_level;
  EXPECT_GT(levels.max_content_light_level,
            base::quantity::Nits<std::uint16_t>());
  EXPECT_EQ(levels.max_frame_average_light_level,
            levels.max_content_light_level);
  EXPECT_GT(std::get<Encoded>(*bright).light_level.max_content_light_level,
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
  ASSERT_TRUE(std::holds_alternative<Encoded>(*encoded));
  EXPECT_EQ(std::get<Encoded>(*encoded).light_level.max_content_light_level,
            base::quantity::Nits<std::uint16_t>());
  EXPECT_EQ(
      std::get<Encoded>(*encoded).light_level.max_frame_average_light_level,
      base::quantity::Nits<std::uint16_t>());
}

// The picture is black where the data window does not reach. The data window
// covers 4 × 2 of the 8 × 6 pixels, a sixth of the picture. The brightest pixel
// is as bright as in a full frame, so MaxCLL is the same. The black lowers the
// mean, so MaxFALL is lower.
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

  // The black pixels change the mean, and not the brightest pixel.
  ASSERT_TRUE(encoded.has_value()) << encoded.error().message();
  ASSERT_TRUE(std::holds_alternative<Encoded>(*encoded));
  ASSERT_TRUE(full.has_value()) << full.error().message();
  ASSERT_TRUE(std::holds_alternative<Encoded>(*full));
  EXPECT_EQ(std::get<Encoded>(*encoded).written.pictures, 2U);
  EXPECT_EQ(std::get<Encoded>(*encoded).light_level.max_content_light_level,
            std::get<Encoded>(*full).light_level.max_content_light_level);
  EXPECT_LT(
      std::get<Encoded>(*encoded).light_level.max_frame_average_light_level,
      std::get<Encoded>(*full).light_level.max_frame_average_light_level);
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
  ASSERT_TRUE(std::holds_alternative<Encoded>(*encoded));
  EXPECT_EQ(std::get<Encoded>(*encoded).light_level.max_content_light_level,
            base::quantity::Nits<std::uint16_t>());
}

// A failure leaves no file behind. The test removes a frame after ReadSequence
// has read it. Encode then fails in its first pass, and neither the movie nor
// its .tmp file is there.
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

// A stop requested before the first frame stops the encode. Encode gives no
// movie, and neither the movie nor its .tmp file is there.
TEST_F(EncodeTest, StopsWhenAStopIsRequested) {
  const auto sequence = ReadSequence(WriteFrames({1.0, 2.0}), kLayer);
  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();
  std::stop_source stop;
  stop.request_stop();

  const auto encoded =
      Encode(*sequence, PathOf("stopped.mp4"), stop.get_token());

  ASSERT_TRUE(encoded.has_value()) << encoded.error().message();
  EXPECT_TRUE(std::holds_alternative<Stopped>(*encoded));
  EXPECT_FALSE(Holds("stopped.mp4"));
  EXPECT_FALSE(Holds("stopped.mp4.tmp"));
}

// A movie that is there stays as it is when the encode that would replace it
// stops, and is replaced by the movie that an encode completes.
TEST_F(EncodeTest, ReplacesAMovieOnlyOnceTheNewOneIsComplete) {
  const auto sequence = ReadSequence(WriteFrames({1.0, 2.0}), kLayer);
  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();
  const std::string movie = PathOf("beauty.mp4");
  std::ofstream(movie) << "an earlier movie\n";
  std::stop_source stop;
  stop.request_stop();

  const auto stopped = Encode(*sequence, movie, stop.get_token());

  ASSERT_TRUE(stopped.has_value()) << stopped.error().message();
  EXPECT_TRUE(std::holds_alternative<Stopped>(*stopped));
  EXPECT_EQ(BytesOf(movie), "an earlier movie\n");

  const auto encoded = Encode(*sequence, movie);

  ASSERT_TRUE(encoded.has_value()) << encoded.error().message();
  ASSERT_TRUE(std::holds_alternative<Encoded>(*encoded));
  EXPECT_EQ(base::quantity::Bytes(BytesOf(movie).size()),
            std::get<Encoded>(*encoded).written.bytes);
  EXPECT_FALSE(Holds("beauty.mp4.tmp"));
}

// Encode fails with kUnavailable when it cannot write the movie. The movie here
// is to go into a directory that does not exist.
TEST_F(EncodeTest, FailsWhenTheMovieCannotBeWritten) {
  const auto sequence = ReadSequence(WriteFrames({1.0, 2.0}), kLayer);
  ASSERT_TRUE(sequence.has_value()) << sequence.error().message();

  const auto encoded = Encode(*sequence, PathOf("no/such/directory/a.mp4"));

  ASSERT_FALSE(encoded.has_value());
  EXPECT_EQ(encoded.error().code(), ErrorCode::kUnavailable)
      << encoded.error().message();
}

// The quality and the speed are two types, and neither is an integer. Code that
// swaps them, or that passes bare integers, does not compile. The compiler
// checks it as it builds this file, so the test does nothing as it runs.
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

// A quality and a speed give back the level that they were made with. umbra
// encodes at quality 20 and speed 6. A default one has level 0. The greatest
// levels, 63 and 8, are allowed.
TEST(EncodingTest, HoldsTheLevelsUmbraEncodesAt) {
  static_assert(kQuality.Level() == 20);
  static_assert(kSpeed.Level() == 6);
  static_assert(Quality().Level() == 0);
  static_assert(Speed().Level() == 0);
  static_assert(Quality(63) == Quality(Quality::kMaxLevel));
  static_assert(Speed(8) == Speed(Speed::kMaxLevel));
}

// A level outside libaom's range stops the program, in every build. A quality
// goes from 0 to 63 and a speed from 0 to 8, so 64, 9 and −1 are refused.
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
