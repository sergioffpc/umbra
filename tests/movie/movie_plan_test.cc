// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the plan of a movie (include/umbra/movie/movie_plan.h): its name,
// the layer that it shows, and the movies that are refused. The module is
// right when:
// - a movie is named after its scene and its product's file, without the
//   separators that the frame token leaves at the ends;
// - the implicit product's movie has the scene's name alone, and no name holds
//   the time of the encode;
// - the color layer is the first that holds the color, whatever the order and
//   the names of the layers;
// - a movie shows the umbraDenoise layer when every frame has it, and the
//   color, as noisy, when none has it. A layer named `denoised` is not the
//   umbraDenoise layer;
// - a product with the umbraDenoise layer in some frames only is refused. The
//   error lists the frames without it, and gives both ways out;
// - --layer decides in every case, and no frame is read for the choice;
// - two products that would make the same movie are refused, and so is a
//   movie that exists already. The refusal says to give --overwrite.

#include "umbra/movie/movie_plan.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"

namespace umbra::movie {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The name of the layer of the denoised color, as `umbra denoise` names it.
constexpr std::string_view kDenoised = "umbraDenoise";

// The movie of `product` in `file`.
MovieFile MovieOf(std::string product, std::filesystem::path file) {
  return {.product = std::move(product), .file = std::move(file)};
}

// A directory of the test's own under GoogleTest's temporary directory,
// empty. Its name holds the number of the process, so two runs of the tests at
// once never share it.
std::filesystem::path EmptyDirectory(std::string_view name) {
  const std::filesystem::path directory =
      std::filesystem::path(::testing::TempDir()) /
      std::format("{}_{}", name, ::getpid());
  std::filesystem::remove_all(directory);
  std::filesystem::create_directories(directory);
  return directory;
}

// `beauty.$F4.exr` without its extension and its token is "beauty.". The
// separator that the token leaves at the end goes, at either end, and
// whichever of the four it is.
TEST(MoviePlanTest, AProductStemLosesTheSeparatorsAtItsEnds) {
  EXPECT_EQ(ProductStem("beauty.", "/Render/beauty"), "beauty");
  EXPECT_EQ(ProductStem("_beauty", "/Render/beauty"), "beauty");
  EXPECT_EQ(ProductStem(".-_ beauty _-.", "/Render/beauty"), "beauty");
  EXPECT_EQ(ProductStem("beauty", "/Render/beauty"), "beauty");
}

// A separator in the middle stays, also where a token stood:
// `beauty.$F4.v2.exr` gives "beauty..v2".
TEST(MoviePlanTest, AProductStemKeepsTheSeparatorsInItsMiddle) {
  EXPECT_EQ(ProductStem("beauty..v2", "/Render/beauty"), "beauty..v2");
  EXPECT_EQ(ProductStem("left eye", "/Render/beauty"), "left eye");
}

// A file named by its frame alone, `$F4.exr`, leaves nothing. The last element
// of the product's path stands for the name.
TEST(MoviePlanTest, AProductStemFallsBackToTheProductsPath) {
  EXPECT_EQ(ProductStem("", "/Render/Products/depth"), "depth");
  EXPECT_EQ(ProductStem("._", "/Render/Products/depth"), "depth");
}

// The name is the scene and the product, joined by `-`. The implicit product
// has no part of its own.
TEST(MoviePlanTest, NamesAMovieAfterItsSceneAndItsProduct) {
  EXPECT_EQ(MovieName("shot010", "beauty"), "shot010-beauty.mp4");
  EXPECT_EQ(MovieName("shot010", std::nullopt), "shot010.mp4");
}

// What a layer holds decides, and not its name or its place: the first color
// is the color layer, though a depth comes before it.
TEST(MoviePlanTest, TheColorLayerIsTheFirstColor) {
  const std::array colors = {
      MovieLayer{.name = "depth", .kind = LayerKind::kOther},
      MovieLayer{.name = "rgba", .kind = LayerKind::kColor},
      MovieLayer{.name = "rgba2", .kind = LayerKind::kColor},
  };
  const std::array others = {
      MovieLayer{.name = "depth", .kind = LayerKind::kOther},
  };

  EXPECT_EQ(DefaultLayer(colors), "rgba");
  EXPECT_EQ(DefaultLayer(others), "");
  EXPECT_EQ(DefaultLayer({}), "");
}

// Initializes OpenImageIO, which writes and reads the frames, once for the
// process.
const std::expected<void, Error>& InitializeOnce() {
  static const std::expected<void, Error> kInitialized =
      base::bridge::oiio::Initialize();
  return kInitialized;
}

// Writes a frame of 2 × 2 pixels at `file`, with a layer for each of `layers`,
// each with the channels R, G and B, and returns its path.
std::string WriteFrame(const std::filesystem::path& file,
                       std::span<const std::string_view> layers) {
  static constexpr std::array<std::string_view, 3> kChannels = {"R", "G", "B"};
  const std::vector<float> pixels(std::size_t{2} * 2 * kChannels.size(), 0.5F);
  std::vector<base::bridge::oiio::ExrLayer> written;
  for (const std::string_view layer : layers) {
    written.push_back({
        .name = layer,
        .channels = kChannels,
        .format = base::bridge::oiio::ChannelFormat::kFloat,
        .pixels = pixels,
    });
  }
  const std::string path = file.string();
  const auto result = base::bridge::oiio::WriteExr({
      .file = path,
      .resolution = {2, 2},
      .data_origin = {0, 0},
      .data_size = {2, 2},
      .layers = written,
      .world_to_camera = {},
      .world_to_ndc = {},
      .pixel_aspect_ratio = 1.0F,
      .chromaticities = std::nullopt,
      .software = "umbra tests",
      .time_code = std::nullopt,
      .frames_per_second = std::nullopt,
      .attributes = {},
  });
  EXPECT_TRUE(result.has_value()) << result.error().message();
  return path;
}

// The movie of the product /Render/beauty, whose color layer is "color", of
// `frames`.
PlannedMovie MovieOfFrames(std::vector<std::string> frames) {
  return {
      .product = "/Render/beauty",
      .file = "final/shot010-beauty.mp4",
      .frames = std::move(frames),
      .directories = {"final/1-3"},
      .layer = "color",
      .unfinished = base::quantity::FrameCount(),
  };
}

// The layers of a frame that `umbra denoise` has denoised, of one that it has
// not, and of one that a run of an earlier build denoised.
constexpr std::array<std::string_view, 2> kDenoisedFrame = {"color", kDenoised};
constexpr std::array<std::string_view, 1> kNoisyFrame = {"color"};
constexpr std::array<std::string_view, 2> kRunDenoisedFrame = {"color",
                                                               "denoised"};

// Every frame has the umbraDenoise layer, so the movie shows it.
TEST(MoviePlanTest, ShowsTheDenoiseLayerWhenEveryFrameHasIt) {
  ASSERT_TRUE(InitializeOnce().has_value());
  const std::filesystem::path directory = EmptyDirectory("umbra_layer_all");
  const PlannedMovie movie = MovieOfFrames({
      WriteFrame(directory / "beauty.1.exr", kDenoisedFrame),
      WriteFrame(directory / "beauty.2.exr", kDenoisedFrame),
  });

  const auto shown = ChooseLayer(movie, "", kDenoised);

  ASSERT_TRUE(shown.has_value()) << shown.error().message();
  EXPECT_EQ(shown->name, kDenoised);
  EXPECT_EQ(shown->choice, LayerChoice::kDenoised);
  std::filesystem::remove_all(directory);
}

// No frame has the umbraDenoise layer, so the movie shows the color, noisy.
// The layer `denoised` of a run does not count.
TEST(MoviePlanTest, ShowsTheNoisyColorWhenNoFrameHasTheDenoiseLayer) {
  ASSERT_TRUE(InitializeOnce().has_value());
  const std::filesystem::path directory = EmptyDirectory("umbra_layer_none");
  const PlannedMovie movie = MovieOfFrames({
      WriteFrame(directory / "beauty.1.exr", kNoisyFrame),
      WriteFrame(directory / "beauty.2.exr", kRunDenoisedFrame),
  });

  const auto shown = ChooseLayer(movie, "", kDenoised);

  ASSERT_TRUE(shown.has_value()) << shown.error().message();
  EXPECT_EQ(shown->name, "color");
  EXPECT_EQ(shown->choice, LayerChoice::kNoisy);
  std::filesystem::remove_all(directory);
}

// Two frames of three have the umbraDenoise layer. The movie would flicker, so
// the product is refused, and the error lists the frame without it, with both
// ways out.
TEST(MoviePlanTest, RefusesAProductWithTheDenoiseLayerInSomeFrames) {
  ASSERT_TRUE(InitializeOnce().has_value());
  const std::filesystem::path directory = EmptyDirectory("umbra_layer_some");
  const PlannedMovie movie = MovieOfFrames({
      WriteFrame(directory / "beauty.1.exr", kDenoisedFrame),
      WriteFrame(directory / "beauty.2.exr", kRunDenoisedFrame),
      WriteFrame(directory / "beauty.3.exr", kDenoisedFrame),
  });

  const auto shown = ChooseLayer(movie, "", kDenoised);

  ASSERT_FALSE(shown.has_value());
  EXPECT_EQ(shown.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_EQ(shown.error().message(),
            "encode: /Render/beauty has the layer 'umbraDenoise' in some "
            "frames only; 1 of its 3 frames lacks it: '" +
                movie.frames.at(1) +
                "'; run umbra denoise to add it, or give --layer=color to "
                "show the color with its noise");
  std::filesystem::remove_all(directory);
}

// --layer decides whatever the frames hold. The frames do not exist, so no
// file is read for the choice.
TEST(MoviePlanTest, TheAskedLayerDecidesWithoutReadingAFrame) {
  const PlannedMovie movie = MovieOfFrames({"gone/beauty.1.exr"});

  const auto color = ChooseLayer(movie, "color", kDenoised);
  const auto denoised = ChooseLayer(movie, kDenoised, kDenoised);

  ASSERT_TRUE(color.has_value()) << color.error().message();
  EXPECT_EQ(color->name, "color");
  EXPECT_EQ(color->choice, LayerChoice::kAsked);
  ASSERT_TRUE(denoised.has_value()) << denoised.error().message();
  EXPECT_EQ(denoised->name, kDenoised);
  EXPECT_EQ(denoised->choice, LayerChoice::kAsked);
}

// A product without a color layer, whose frames have no umbraDenoise layer,
// has nothing to show by default.
TEST(MoviePlanTest, RefusesAProductWithNothingToShow) {
  ASSERT_TRUE(InitializeOnce().has_value());
  const std::filesystem::path directory = EmptyDirectory("umbra_layer_depth");
  static constexpr std::array<std::string_view, 1> kDepth = {"depth"};
  PlannedMovie movie =
      MovieOfFrames({WriteFrame(directory / "depth.1.exr", kDepth)});
  movie.layer.clear();

  const auto shown = ChooseLayer(movie, "", kDenoised);

  ASSERT_FALSE(shown.has_value());
  EXPECT_EQ(shown.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_EQ(shown.error().message(),
            "encode: /Render/beauty has no color var, and its frames have no "
            "layer 'umbraDenoise'; choose its layer with --layer");
  std::filesystem::remove_all(directory);
}

// A frame that cannot be read is a failure of the machine, and not a usage
// error. The error names the product.
TEST(MoviePlanTest, FailsWhenAFrameCannotBeRead) {
  ASSERT_TRUE(InitializeOnce().has_value());
  const std::filesystem::path directory = EmptyDirectory("umbra_layer_gone");
  const PlannedMovie movie = MovieOfFrames({(directory / "gone.exr").string()});

  const auto shown = ChooseLayer(movie, "", kDenoised);

  ASSERT_FALSE(shown.has_value());
  EXPECT_NE(shown.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_TRUE(std::string(shown.error().message())
                  .starts_with("encode: /Render/beauty"))
      << shown.error().message();
  std::filesystem::remove_all(directory);
}

// `a/beauty.$F4.exr` and `b/beauty.$F4.exr` of one scene give the same movie
// when neither directory comes before the token. The error names both
// products and the file.
TEST(MoviePlanTest, RefusesTwoProductsWithOneMovie) {
  const std::vector<MovieFile> planned = {
      MovieOf("/Render/beauty", "final/shot010-beauty.mp4"),
      MovieOf("/Render/depth", "final/shot010-depth.mp4"),
  };

  const auto other = CheckMovieFile(
      MovieOf("/Render/albedo", "final/shot010-albedo.mp4"), planned);
  const auto same = CheckMovieFile(
      MovieOf("/Render/beauty2", "final/shot010-beauty.mp4"), planned);

  EXPECT_TRUE(other.has_value());
  ASSERT_FALSE(same.has_value());
  EXPECT_EQ(same.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_EQ(same.error().message(),
            "encode: /Render/beauty and /Render/beauty2 would both make "
            "'final/shot010-beauty.mp4'; give their productNames different "
            "file names");
}

// The advice names one movie as "it", and several as "them".
TEST(MoviePlanTest, SaysToGiveOverwriteToEncodeAgain) {
  const std::array<std::filesystem::path, 1> one = {"final/beauty.mp4"};
  const std::array<std::filesystem::path, 2> two = {"final/beauty.mp4",
                                                    "final/albedo.mp4"};

  EXPECT_EQ(OverwriteToEncodeAgain(one),
            "'final/beauty.mp4' exists already; give --overwrite to replace "
            "it");
  EXPECT_EQ(OverwriteToEncodeAgain(two),
            "'final/beauty.mp4', 'final/albedo.mp4' exist already; give "
            "--overwrite to replace them");
}

// Of three movies, two exist. The error names both, and leaves out the third.
// Nothing is deleted.
TEST(MoviePlanTest, RefusesEveryMovieThatExists) {
  const std::filesystem::path directory = EmptyDirectory("umbra_movie_plan");
  const std::vector<MovieFile> movies = {
      MovieOf("/Render/beauty", directory / "a-beauty.mp4"),
      MovieOf("/Render/depth", directory / "a-depth.mp4"),
      MovieOf("/Render/albedo", directory / "a-albedo.mp4"),
  };
  {
    const std::ofstream beauty(movies.at(0).file);
  }
  {
    const std::ofstream albedo(movies.at(2).file);
  }

  const auto checked = CheckNoMovieExists(movies);

  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_EQ(checked.error().message(),
            "encode: '" + movies.at(0).file.string() + "', '" +
                movies.at(2).file.string() +
                "' exist already; give --overwrite to replace them");
  EXPECT_TRUE(std::filesystem::exists(movies.at(0).file));
  std::filesystem::remove_all(directory);
}

// A file whose name is longer than a file system takes cannot be checked. That
// is a failure of the machine, and not a movie that exists.
TEST(MoviePlanTest, FailsWhenAMovieCannotBeChecked) {
  const std::vector<MovieFile> movies = {
      MovieOf("/Render/beauty", std::filesystem::path(::testing::TempDir()) /
                                    (std::string(4096, 'a') + ".mp4")),
  };

  const auto checked = CheckNoMovieExists(movies);

  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().code(), ErrorCode::kUnavailable);
  EXPECT_TRUE(std::string(checked.error().message())
                  .starts_with("encode: cannot check"))
      << checked.error().message();
}

// Movies that do not exist yet are fine, and so are no movies at all.
TEST(MoviePlanTest, AcceptsMoviesThatDoNotExist) {
  const std::filesystem::path directory =
      EmptyDirectory("umbra_movie_plan_new");
  const std::vector<MovieFile> movies = {
      MovieOf("/Render/beauty", directory / "a-beauty.mp4"),
  };

  EXPECT_TRUE(CheckNoMovieExists(movies).has_value());
  EXPECT_TRUE(CheckNoMovieExists({}).has_value());
  std::filesystem::remove_all(directory);
}

}  // namespace
}  // namespace umbra::movie
