// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the file of figures of `umbra encode` is built, written and read. What
// it holds is in include/umbra/movie/encode_stats.h.
//
// Writing the file:
// 1. Build the text of the whole object.
// 2. Write it to `<name>.<process>.tmp` beside the file, and close it.
// 3. Rename it to the file's name. Inside one directory, rename(2) replaces the
//    name in one step (POSIX).
// 4. If a step fails, remove the temporary file.
//
// Reading the file checks its schema first, then each entry. A field that is
// missing, or of another kind, refuses the whole file, since a script that
// wrote it is not umbra.

#include "umbra/movie/encode_stats.h"

#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/bridge/ffmpeg/movie.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/rational.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/movie/encode.h"
#include "umbra/movie/movie_plan.h"

namespace umbra::movie {
namespace {

using ::umbra::base::bridge::json::Find;
using ::umbra::base::bridge::json::Member;
using ::umbra::base::bridge::json::Object;
using ::umbra::base::bridge::json::Value;
using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// A time code as the file holds it: an integer when it is one, such as 1001,
// and else a number, such as 12.5.
Value TimeCodeValue(base::quantity::TimeCode time_code) {
  const double value = time_code.Value();
  constexpr double kLargestExact = 9007199254740992.0;  // 2⁵³
  if (value == static_cast<double>(static_cast<std::int64_t>(value)) &&
      value > -kLargestExact && value < kLargestExact) {
    return static_cast<std::int64_t>(value);
  }
  return value;
}

// The entry of `movie`, without its name, which keys it.
Value EntryOf(const EncodedMovie& movie) {
  return Object{
      {.name = "product", .value = movie.product},
      {.name = "layer", .value = movie.layer},
      {.name = "frames", .value = movie.frames},
      {.name = "first_frame", .value = TimeCodeValue(movie.first_frame)},
      {.name = "last_frame", .value = TimeCodeValue(movie.last_frame)},
      {.name = "unfinished_frames", .value = movie.unfinished},
      {
          .name = "frame_rate",
          .value =
              Object{
                  {.name = "numerator", .value = movie.frame_rate.Numerator()},
                  {
                      .name = "denominator",
                      .value = movie.frame_rate.Denominator(),
                  },
              },
      },
      {.name = "width", .value = movie.size.at(0)},
      {.name = "height", .value = movie.size.at(1)},
      {.name = "bytes", .value = movie.bytes},
      {
          .name = "max_cll_nits",
          .value = movie.light_level.max_content_light_level.Value(),
      },
      {
          .name = "max_fall_nits",
          .value = movie.light_level.max_frame_average_light_level.Value(),
      },
      {.name = "seconds", .value = movie.time.count()},
      {.name = "encoded_at", .value = movie.encoded_at},
  };
}

// The path of the file in the settings' directory `settings`.
std::filesystem::path FileIn(const std::filesystem::path& settings) {
  return settings / kEncodeStatsFile;
}

// The error for the file at `path` that cannot be written, for `cause`.
Error CannotWrite(const std::filesystem::path& path, std::string_view cause) {
  return {ErrorCode::kUnavailable,
          std::format("cannot write the stats file '{}': {}", path.string(),
                      cause)};
}

// Writes `text` into the file at `path`, which it creates or empties. Fails
// with kUnavailable, naming the file and the cause, when the file cannot be
// created, written or closed.
std::expected<void, Error> WriteText(const std::filesystem::path& path,
                                     std::string_view text) {
  errno = 0;
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file.write(text.data(), static_cast<std::streamsize>(text.size()));
  file.close();
  if (file.fail()) {
    const int number = errno;
    const std::string cause = number == 0
                                  ? std::string("the write failed")
                                  : std::generic_category().message(number);
    return std::unexpected(CannotWrite(path, cause));
  }
  return {};
}

// The error that refuses the file at `path`, for `cause`.
Error Refused(const std::filesystem::path& path, std::string_view cause) {
  return {ErrorCode::kInvalidArgument,
          std::format("the stats file '{}' {}", path.string(), cause)};
}

// The value of the member `name` of `object` as an unsigned integer, if it
// is one no larger than `largest`.
std::optional<std::uint64_t> UnsignedOf(const Value& object,
                                        std::string_view name,
                                        std::uint64_t largest) {
  const Value* const value = Find(object, name);
  if (value == nullptr) {
    return std::nullopt;
  }
  const auto* const whole = std::get_if<std::uint64_t>(&value->data());
  if (whole == nullptr || *whole > largest) {
    return std::nullopt;
  }
  return *whole;
}

// The value of the member `name` of `object` as a number, if it is one.
std::optional<double> NumberOf(const Value& object, std::string_view name) {
  const Value* const value = Find(object, name);
  if (value == nullptr) {
    return std::nullopt;
  }
  if (const auto* const whole = std::get_if<std::uint64_t>(&value->data())) {
    return static_cast<double>(*whole);
  }
  if (const auto* const negative = std::get_if<std::int64_t>(&value->data())) {
    return static_cast<double>(*negative);
  }
  if (const auto* const number = std::get_if<double>(&value->data())) {
    return *number;
  }
  return std::nullopt;
}

// The value of the member `name` of `object` as text, if it is text.
std::optional<std::string> TextOf(const Value& object, std::string_view name) {
  const Value* const value = Find(object, name);
  if (value == nullptr) {
    return std::nullopt;
  }
  const auto* const text = std::get_if<std::string>(&value->data());
  return text == nullptr ? std::nullopt : std::optional<std::string>(*text);
}

// The frame rate of `entry`, if its numerator and denominator make one: a
// numerator that an int32 holds, and a denominator from 1.
std::optional<base::quantity::Rational> FrameRateOf(const Value& entry) {
  const Value* const rate = Find(entry, "frame_rate");
  if (rate == nullptr) {
    return std::nullopt;
  }
  constexpr std::uint64_t kLargest = std::numeric_limits<std::int32_t>::max();
  const auto numerator = UnsignedOf(*rate, "numerator", kLargest);
  const auto denominator = UnsignedOf(*rate, "denominator", kLargest);
  if (!numerator.has_value() || !denominator.has_value() || *denominator == 0) {
    return std::nullopt;
  }
  return base::quantity::Rational(static_cast<std::int32_t>(*numerator),
                                  static_cast<std::int32_t>(*denominator));
}

// The counts and sizes of an entry, each as its member holds it.
struct EntryNumbers {
  // How many frames the movie shows.
  std::optional<std::uint64_t> frames;
  // How many of them were not finished.
  std::optional<std::uint64_t> unfinished;
  // The width and the height of the picture, in pixels.
  std::optional<std::uint64_t> width;
  std::optional<std::uint64_t> height;
  // The size of the file, in bytes.
  std::optional<std::uint64_t> bytes;
  // MaxCLL and MaxFALL, in cd/m².
  std::optional<std::uint64_t> max_cll;
  std::optional<std::uint64_t> max_fall;
};

// The counts and sizes of `entry`, each none when it is missing or does not
// fit its field.
EntryNumbers NumbersOf(const Value& entry) {
  constexpr std::uint64_t kCount = std::numeric_limits<std::uint32_t>::max();
  constexpr std::uint64_t kPixels = std::numeric_limits<std::int32_t>::max();
  constexpr std::uint64_t kNits = std::numeric_limits<std::uint16_t>::max();
  return {
      .frames = UnsignedOf(entry, "frames", kCount),
      .unfinished = UnsignedOf(entry, "unfinished_frames", kCount),
      .width = UnsignedOf(entry, "width", kPixels),
      .height = UnsignedOf(entry, "height", kPixels),
      .bytes =
          UnsignedOf(entry, "bytes", std::numeric_limits<std::uint64_t>::max()),
      .max_cll = UnsignedOf(entry, "max_cll_nits", kNits),
      .max_fall = UnsignedOf(entry, "max_fall_nits", kNits),
  };
}

// Whether `numbers` holds every count and size.
bool IsComplete(const EntryNumbers& numbers) {
  return numbers.frames.has_value() && numbers.unfinished.has_value() &&
         numbers.width.has_value() && numbers.height.has_value() &&
         numbers.bytes.has_value() && numbers.max_cll.has_value() &&
         numbers.max_fall.has_value();
}

// MaxCLL and MaxFALL of `numbers`, which IsComplete accepts.
base::bridge::ffmpeg::ContentLightLevel LightLevelOf(
    const EntryNumbers& numbers) {
  using Nits = base::quantity::Nits<std::uint16_t>;
  return {
      .max_content_light_level =
          Nits(static_cast<std::uint16_t>(numbers.max_cll.value_or(0))),
      .max_frame_average_light_level =
          Nits(static_cast<std::uint16_t>(numbers.max_fall.value_or(0))),
  };
}

// The figures of the movie `name`, whose entry is `entry`. None when a field
// is missing or of another kind.
std::optional<EncodedMovie> MovieOf(std::string name, const Value& entry) {
  auto product = TextOf(entry, "product");
  auto layer = TextOf(entry, "layer");
  auto encoded_at = TextOf(entry, "encoded_at");
  const auto first = NumberOf(entry, "first_frame");
  const auto last = NumberOf(entry, "last_frame");
  const auto seconds = NumberOf(entry, "seconds");
  const auto rate = FrameRateOf(entry);
  const EntryNumbers numbers = NumbersOf(entry);
  if (!product.has_value() || !layer.has_value() || !encoded_at.has_value() ||
      !first.has_value() || !last.has_value() || !seconds.has_value() ||
      !rate.has_value() || !IsComplete(numbers)) {
    return std::nullopt;
  }
  return EncodedMovie{
      .name = std::move(name),
      .product = *std::move(product),
      .layer = *std::move(layer),
      .frames = base::quantity::FrameCount(
          static_cast<std::uint32_t>(numbers.frames.value_or(0))),
      .first_frame = base::quantity::TimeCode(*first),
      .last_frame = base::quantity::TimeCode(*last),
      .unfinished = base::quantity::FrameCount(
          static_cast<std::uint32_t>(numbers.unfinished.value_or(0))),
      .frame_rate = *rate,
      .size =
          {
              static_cast<std::int32_t>(numbers.width.value_or(0)),
              static_cast<std::int32_t>(numbers.height.value_or(0)),
          },
      .bytes = base::quantity::Bytes(numbers.bytes.value_or(0)),
      .light_level = LightLevelOf(numbers),
      .time = std::chrono::duration<double>(*seconds),
      .encoded_at = *std::move(encoded_at),
  };
}

// Reads the whole of the file at `path`. None when there is no file. Fails
// with kUnavailable, naming the file, when it cannot be read.
std::expected<std::optional<std::string>, Error> ReadText(
    const std::filesystem::path& path) {
  std::error_code error;
  if (!std::filesystem::exists(path, error)) {
    if (error == std::error_code()) {
      return std::nullopt;
    }
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("cannot read the stats file '{}': {}", path.string(),
                          error.message())));
  }
  std::ifstream file(path, std::ios::binary);
  std::string text(std::istreambuf_iterator<char>(file), {});
  if (!file.good() && !file.eof()) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("cannot read the stats file '{}'", path.string())));
  }
  return text;
}

// The movies of `report`, the object of the file at `path`. Fails with
// kInvalidArgument, naming the file, when its schema is not
// kEncodeStatsSchema or an entry is refused.
std::expected<std::vector<EncodedMovie>, Error> MoviesOf(
    const Value& report, const std::filesystem::path& path) {
  const auto schema =
      UnsignedOf(report, "schema", std::numeric_limits<std::uint64_t>::max());
  if (schema != std::optional<std::uint64_t>(kEncodeStatsSchema)) {
    return std::unexpected(
        Refused(path, std::format("is not of schema {}", kEncodeStatsSchema)));
  }
  const Value* const movies = Find(report, "movies");
  const auto* const members =
      movies == nullptr ? nullptr : std::get_if<Object>(&movies->data());
  if (members == nullptr) {
    return std::unexpected(Refused(path, "has no object 'movies'"));
  }
  std::vector<EncodedMovie> read;
  read.reserve(members->size());
  for (const Member& member : *members) {
    auto movie = MovieOf(member.name, member.value);
    if (!movie.has_value()) {
      return std::unexpected(Refused(
          path, std::format("has an entry '{}' that lacks a field, or holds "
                            "one of another kind",
                            member.name)));
    }
    read.push_back(*std::move(movie));
  }
  return read;
}

}  // namespace

std::string EncodeTime(std::chrono::system_clock::time_point when) {
  return std::format("{:%FT%TZ}",
                     std::chrono::floor<std::chrono::seconds>(when));
}

EncodedMovie EncodedMovieOf(const PlannedMovie& movie, const Sequence& sequence,
                            const Encoded& encoded,
                            const std::filesystem::path& settings,
                            std::chrono::system_clock::time_point when) {
  return {
      .name = movie.file.lexically_relative(settings).generic_string(),
      .product = movie.product,
      .layer = sequence.layer,
      .frames = base::quantity::FrameCount(
          static_cast<std::uint32_t>(sequence.files.size())),
      .first_frame = sequence.first,
      .last_frame = sequence.last,
      .unfinished = movie.unfinished,
      .frame_rate = sequence.frame_rate,
      .size = sequence.size,
      .bytes = encoded.written.bytes,
      .light_level = encoded.light_level,
      .time = encoded.time,
      .encoded_at = EncodeTime(when),
  };
}

Value MoviesObject(std::span<const EncodedMovie> movies) {
  Object members;
  members.reserve(movies.size());
  for (const EncodedMovie& movie : movies) {
    members.push_back({.name = movie.name, .value = EntryOf(movie)});
  }
  return members;
}

std::expected<void, Error> WriteEncodeStats(
    const std::filesystem::path& settings,
    std::span<const EncodedMovie> movies) {
  const std::filesystem::path path = FileIn(settings);
  auto text = base::bridge::json::Serialize(Object{
      {.name = "schema", .value = kEncodeStatsSchema},
      {.name = "movies", .value = MoviesObject(movies)},
  });
  if (!text.has_value()) {
    return std::unexpected(
        Error(text.error().code(),
              std::format("cannot write the stats file '{}': {}", path.string(),
                          text.error().message())));
  }
  text->push_back('\n');
  std::filesystem::path temporary = path;
  temporary += std::format(".{}.tmp", ::getpid());
  std::error_code error;
  if (auto written = WriteText(temporary, *text); !written.has_value()) {
    std::filesystem::remove(temporary, error);
    return written;
  }
  std::filesystem::rename(temporary, path, error);
  if (error != std::error_code()) {
    std::filesystem::remove(temporary, error);
    return std::unexpected(CannotWrite(path, error.message()));
  }
  return {};
}

std::expected<std::optional<std::vector<EncodedMovie>>, Error> ReadEncodeStats(
    const std::filesystem::path& settings) {
  const std::filesystem::path path = FileIn(settings);
  const auto text = ReadText(path);
  if (!text.has_value()) {
    return std::unexpected(text.error());
  }
  if (!text->has_value()) {
    return std::nullopt;
  }
  const auto report = base::bridge::json::Parse(**text);
  if (!report.has_value()) {
    return std::unexpected(Refused(
        path, std::format("is not JSON: {}", report.error().message())));
  }
  auto movies = MoviesOf(*report, path);
  if (!movies.has_value()) {
    return std::unexpected(movies.error());
  }
  return *std::move(movies);
}

}  // namespace umbra::movie
