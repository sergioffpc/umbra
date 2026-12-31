// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests that a finished movie says where its color samples lie
// (include/umbra/base/bridge/ffmpeg/movie.h). A player reads the position from
// two places, and the tests read the movie's bytes at both:
// - the av1C box of the MP4 file, which holds the position in a field of its
//   own;
// - the sequence header of the AV1 stream. The av1C box keeps a copy of it, and
//   the stream itself starts with it.
//
// Both write the position as two bits. AV1 gives the number 2 to a sample on
// the top left pixel of its block, and 0 to a position that is not known.

#include "umbra/base/bridge/ffmpeg/movie.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "umbra/base/bridge/ffmpeg/ffmpeg.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/rational.h"

namespace umbra::base::bridge::ffmpeg {
namespace {

// AV1's number of a color sample on the top left pixel of its block,
// CSP_COLOCATED in its specification.
constexpr unsigned kCspColocated = 2;

// A test that writes a movie into a directory of its own. SetUp creates the
// directory under GoogleTest's temporary directory, with the process id in its
// name. TearDown removes it, with the movie or what is left of one.
class MovieTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(Initialize().has_value());
    std::filesystem::create_directories(directory_);
  }

  void TearDown() override {
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
  }

  // The path of the movie that the test writes.
  [[nodiscard]] std::string File() const {
    return (directory_ / "movie.mp4").string();
  }

 private:
  // The directory the test writes into.
  std::filesystem::path directory_ =
      std::filesystem::path(::testing::TempDir()) /
      std::format("umbra_ffmpeg_{}", ::getpid());
};

// Writes a movie of one gray picture of 16 × 16 pixels into `file`, and returns
// its bytes. They are empty when the movie could not be written, and the test
// has then failed.
std::string BytesOfAMovie(const std::string& file) {
  auto movie = Movie::Open({
      .file = file,
      .size = {16, 16},
      .frame_rate = quantity::Rational(24, 1),
      .color = {},
      .mastering_display =
          {
              .primaries = {{{.x = 0.680, .y = 0.320},
                             {.x = 0.265, .y = 0.690},
                             {.x = 0.150, .y = 0.060}}},
              .white_point = {.x = 0.3127, .y = 0.3290},
              .min_luminance = quantity::Nits<double>(0.0001),
              .max_luminance = quantity::Nits<double>(1000.0),
          },
      .content_light_level = {},
      .encoding = {.quality = Quality(20), .speed = Speed(8), .threads = 1},
  });
  if (!movie.has_value()) {
    ADD_FAILURE() << movie.error().message();
    return {};
  }
  const std::vector<std::uint16_t> luma(256, 500);
  const std::vector<std::uint16_t> chroma(64, 512);
  const auto written =
      movie->Append({.y = luma, .cb = chroma, .cr = chroma}).and_then([&] {
        return movie->Finish();
      });
  if (!written.has_value()) {
    ADD_FAILURE() << written.error().message();
    return {};
  }
  std::ifstream stream(file, std::ios::binary);
  return {std::istreambuf_iterator<char>(stream),
          std::istreambuf_iterator<char>()};
}

// The byte of `bytes` at `index`, as a number from 0 to 255.
unsigned ByteAt(const std::string& bytes, std::size_t index) {
  return static_cast<std::uint8_t>(bytes.at(index));
}

// The content of the av1C box of the movie `bytes`. A box is its size in four
// bytes, the greatest first, then its type in four letters, then its content.
// The size counts all three. The content is empty when there is no such box.
std::string Av1cOf(const std::string& bytes) {
  const std::size_t type = bytes.find("av1C");
  if (type == std::string::npos || type < 4) {
    ADD_FAILURE() << "the movie has no av1C box";
    return {};
  }
  std::size_t size = 0;
  for (std::size_t index = type - 4; index < type; ++index) {
    size = (size * 256) + ByteAt(bytes, index);
  }
  return bytes.substr(type + 4, size - 8);
}

// The position of the color samples that the sequence header `header` says.
// The header ends with these bits, from first to last:
//
//   … position    separate_uv_delta_q  film_grain_params_present  1  0 … 0
//     (2 bits)    (1 bit)              (1 bit)
//
// The 1 marks the end, and the zeros fill the last byte. So the function finds
// the last 1 of the header, and reads the position three to four bits before
// it.
unsigned PositionIn(const std::string& header) {
  std::size_t last = (header.size() * 8) - 1;
  // The bit `index` of the header, from the top bit of the first byte.
  const auto bit = [&header](std::size_t index) {
    return (ByteAt(header, index / 8) >> (7 - (index % 8))) & 1U;
  };
  while (last > 4 && bit(last) == 0) {
    --last;
  }
  return (bit(last - 4) << 1U) | bit(last - 3);
}

// The av1C box and the stream both say that the color samples lie on the top
// left pixel of their blocks. In the box, the position is the two lowest bits
// of the third byte. After its first four bytes, the box holds the stream's
// sequence header. The movie holds the same header a second time before the
// box, at the start of the stream.
TEST_F(MovieTest, SaysWhereTheColorSamplesLie) {
  const std::string bytes = BytesOfAMovie(File());
  const std::string av1c = Av1cOf(bytes);
  ASSERT_GT(av1c.size(), 4U);

  EXPECT_EQ(ByteAt(av1c, 2) & 3U, kCspColocated);

  const std::string header = av1c.substr(4);
  EXPECT_EQ(PositionIn(header), kCspColocated);
  EXPECT_LT(bytes.find(header), bytes.find("av1C"));
}

}  // namespace
}  // namespace umbra::base::bridge::ffmpeg
