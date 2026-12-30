// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the plan of a movie (include/umbra/movie/movie_plan.h): its name,
// the layer that it shows, and the movies that are refused. The module is
// right when:
// - a movie is named after its scene and its product's file, without the
//   separators that the frame token leaves at the ends;
// - the implicit product's movie has the scene's name alone, and a timestamp
//   ends any name that has one;
// - a movie shows the denoised color before the color, whatever the order and
//   the names of the layers;
// - two products that would make the same movie are refused, and so is a
//   movie that exists already. umbra replaces no movie.

#include "umbra/movie/movie_plan.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"

namespace umbra::movie {
namespace {

using ::umbra::base::core::ErrorCode;

// The planned movie of `product` in `file`, with no frames.
PlannedMovie MovieOf(std::string product, std::filesystem::path file) {
  return {
      .product = std::move(product),
      .file = std::move(file),
      .frames = {},
      .directories = {},
      .layer = {},
      .unfinished = {},
  };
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

// The name is the scene, the product and the timestamp, joined by `-`. The
// implicit product has no part of its own, and finished frames no timestamp.
TEST(MoviePlanTest, NamesAMovieAfterItsSceneAndItsProduct) {
  const MovieNaming final_movie{.scene = "shot010", .timestamp = {}};
  const MovieNaming review{.scene = "shot010", .timestamp = "20261227154210"};

  EXPECT_EQ(MovieName(final_movie, "beauty"), "shot010-beauty.mp4");
  EXPECT_EQ(MovieName(final_movie, std::nullopt), "shot010.mp4");
  EXPECT_EQ(MovieName(review, "beauty"), "shot010-beauty-20261227154210.mp4");
  EXPECT_EQ(MovieName(review, std::nullopt), "shot010-20261227154210.mp4");
}

// What a layer holds decides, and not its name or its place: the denoised
// color comes before the color, though the color is first.
TEST(MoviePlanTest, ShowsTheDenoisedColorBeforeTheColor) {
  const std::array layers = {
      MovieLayer{.name = "depth", .kind = LayerKind::kOther},
      MovieLayer{.name = "rgba", .kind = LayerKind::kColor},
      MovieLayer{.name = "clean", .kind = LayerKind::kDenoisedColor},
      MovieLayer{.name = "clean2", .kind = LayerKind::kDenoisedColor},
  };

  EXPECT_EQ(DefaultLayer(layers), "clean");
}

// Without a denoised color, the first color shows. With neither, no layer is
// the default.
TEST(MoviePlanTest, ShowsTheFirstColorWithoutADenoisedOne) {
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

// `a/beauty.$F4.exr` and `b/beauty.$F4.exr` of one scene give the same movie
// when neither directory comes before the token. The error names both
// products and the file.
TEST(MoviePlanTest, RefusesTwoProductsWithOneMovie) {
  const std::vector<PlannedMovie> planned = {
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
TEST(MoviePlanTest, SaysToRemoveTheMoviesToEncodeAgain) {
  const std::array<std::filesystem::path, 1> one = {"final/beauty.mp4"};
  const std::array<std::filesystem::path, 2> two = {"final/beauty.mp4",
                                                    "final/albedo.mp4"};

  EXPECT_EQ(RemoveToEncodeAgain(one),
            "remove 'final/beauty.mp4' to encode it again");
  EXPECT_EQ(RemoveToEncodeAgain(two),
            "remove 'final/beauty.mp4', 'final/albedo.mp4' to encode them "
            "again");
}

// Of three movies, two exist. The error names both, so that the user removes
// them at once, and leaves out the third. Nothing is deleted.
TEST(MoviePlanTest, RefusesEveryMovieThatExists) {
  const std::filesystem::path directory = EmptyDirectory("umbra_movie_plan");
  const std::vector<PlannedMovie> movies = {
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
            "encode: umbra never replaces a movie; remove '" +
                movies.at(0).file.string() + "', '" +
                movies.at(2).file.string() + "' to encode them again");
  EXPECT_TRUE(std::filesystem::exists(movies.at(0).file));
  std::filesystem::remove_all(directory);
}

// A file whose name is longer than a file system takes cannot be checked. That
// is a failure of the machine, and not a movie that exists.
TEST(MoviePlanTest, FailsWhenAMovieCannotBeChecked) {
  const std::vector<PlannedMovie> movies = {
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
  const std::vector<PlannedMovie> movies = {
      MovieOf("/Render/beauty", directory / "a-beauty.mp4"),
  };

  EXPECT_TRUE(CheckNoMovieExists(movies).has_value());
  EXPECT_TRUE(CheckNoMovieExists({}).has_value());
  std::filesystem::remove_all(directory);
}

}  // namespace
}  // namespace umbra::movie
