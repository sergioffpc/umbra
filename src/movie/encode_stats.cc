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
// wrote it is not umbra. An EntryReader reads every field of an entry once, and
// keeps the name of the first that it refuses.
//
// The date and the time of an encode stay a std::chrono time point in the
// code. Only the file holds them as text, "2026-12-27T15:42:10Z".

#include "umbra/movie/encode_stats.h"

#include <unistd.h>

#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iterator>
#include <limits>
#include <memory>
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

// `when` as the file holds it: in UTC, as ISO 8601 writes it,
// "2026-12-27T15:42:10Z".
std::string TimeText(std::chrono::sys_seconds when) {
  return std::format("{:%FT%TZ}", when);
}

// The whole number of `digits` characters of `text` from `offset`, or none
// when they are not all digits.
std::optional<int> DigitsAt(std::string_view text, std::size_t offset,
                            std::size_t digits) {
  const std::string_view part = text.substr(offset, digits);
  int number = 0;
  const char* const first = std::to_address(part.begin());
  const char* const last = std::to_address(part.end());
  const auto [end, error] = std::from_chars(first, last, number);
  if (error != std::errc() || end != last || part.size() != digits) {
    return std::nullopt;
  }
  return number;
}

// The time of `text`, written as TimeText writes it, or none when `text` is
// written otherwise or names no day of the calendar.
std::optional<std::chrono::sys_seconds> TimeOf(std::string_view text) {
  constexpr std::string_view kShape = "0000-00-00T00:00:00Z";
  for (std::size_t index = 0; index < kShape.size(); ++index) {
    if (index >= text.size() ||
        (kShape.at(index) != '0' && kShape.at(index) != text.at(index))) {
      return std::nullopt;
    }
  }
  const auto year = DigitsAt(text, 0, 4);
  const auto month = DigitsAt(text, 5, 2);
  const auto day = DigitsAt(text, 8, 2);
  const auto hours = DigitsAt(text, 11, 2);
  const auto minutes = DigitsAt(text, 14, 2);
  const auto seconds = DigitsAt(text, 17, 2);
  if (text.size() != kShape.size() || !year || !month || !day || !hours ||
      !minutes || !seconds || *hours > 23 || *minutes > 59 || *seconds > 59) {
    return std::nullopt;
  }
  const std::chrono::year_month_day date{
      std::chrono::year(*year),
      std::chrono::month(static_cast<unsigned>(*month)),
      std::chrono::day(static_cast<unsigned>(*day))};
  if (!date.ok()) {
    return std::nullopt;
  }
  return std::chrono::sys_days(date) + std::chrono::hours(*hours) +
         std::chrono::minutes(*minutes) + std::chrono::seconds(*seconds);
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
      {.name = "encoded_at", .value = TimeText(movie.encoded_at)},
  };
}

// The error for the file at `path` that cannot be written, for `cause`. Its
// code is `code`.
Error CannotWrite(const std::filesystem::path& path, std::string_view cause,
                  ErrorCode code = ErrorCode::kUnavailable) {
  return {code, std::format("cannot write the stats file '{}': {}",
                            path.string(), cause)};
}

// The error for the file at `path` that cannot be read, for `cause`.
Error CannotRead(const std::filesystem::path& path, std::string_view cause) {
  return {
      ErrorCode::kUnavailable,
      std::format("cannot read the stats file '{}': {}", path.string(), cause)};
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

// Reads the fields of an entry, each once. A field that is missing, or of
// another kind, gives a value that stands in for it, and the reader keeps the
// name of the first such field. The entry is then refused, and the values are
// not used.
class EntryReader {
 public:
  // The member `name` of `object` as text.
  std::string Text(const Value& object, std::string_view name) {
    const Value* const value = Find(object, name);
    const auto* const text =
        value == nullptr ? nullptr : std::get_if<std::string>(&value->data());
    if (text == nullptr) {
      Refuse(name);
      return {};
    }
    return *text;
  }

  // The member `name` of `object` as an unsigned integer from `smallest` to
  // `largest`. It stands in with `smallest`.
  std::uint64_t Unsigned(const Value& object, std::string_view name,
                         std::uint64_t smallest, std::uint64_t largest) {
    const Value* const value = Find(object, name);
    const auto* const whole =
        value == nullptr ? nullptr : std::get_if<std::uint64_t>(&value->data());
    if (whole == nullptr || *whole < smallest || *whole > largest) {
      Refuse(name);
      return smallest;
    }
    return *whole;
  }

  // The member `name` of `object` as a number, which may be an integer.
  double Number(const Value& object, std::string_view name) {
    const Value* const value = Find(object, name);
    if (value != nullptr) {
      if (const auto* const whole =
              std::get_if<std::uint64_t>(&value->data())) {
        return static_cast<double>(*whole);
      }
      if (const auto* const signed_whole =
              std::get_if<std::int64_t>(&value->data())) {
        return static_cast<double>(*signed_whole);
      }
      if (const auto* const number = std::get_if<double>(&value->data())) {
        return *number;
      }
    }
    Refuse(name);
    return 0.0;
  }

  // The member `name` of `object` as a time, written as TimeText writes it.
  std::chrono::sys_seconds Time(const Value& object, std::string_view name) {
    const auto time = TimeOf(Text(object, name));
    if (!time.has_value()) {
      Refuse(name);
      return {};
    }
    return *time;
  }

  // The member `name` of `object` as an object, or null when it is none.
  const Value& Child(const Value& object, std::string_view name) {
    static const Value kNull;
    const Value* const value = Find(object, name);
    if (value == nullptr || !std::holds_alternative<Object>(value->data())) {
      Refuse(name);
      return kNull;
    }
    return *value;
  }

  // The name of the first field refused, or none.
  [[nodiscard]] const std::optional<std::string>& refused() const {
    return refused_;
  }

 private:
  // Notes `name` as refused, unless a field before it is.
  void Refuse(std::string_view name) {
    if (!refused_.has_value()) {
      refused_ = std::string(name);
    }
  }

  // See refused().
  std::optional<std::string> refused_;
};

// The frame rate of `entry`, read by `reader`.
base::quantity::Rational FrameRateOf(EntryReader& reader, const Value& entry) {
  constexpr std::uint64_t kLargest = std::numeric_limits<std::int32_t>::max();
  const Value& rate = reader.Child(entry, "frame_rate");
  return base::quantity::Rational(static_cast<std::int32_t>(reader.Unsigned(
                                      rate, "numerator", 0, kLargest)),
                                  static_cast<std::int32_t>(reader.Unsigned(
                                      rate, "denominator", 1, kLargest)));
}

// MaxCLL and MaxFALL of `entry`, read by `reader`.
base::bridge::ffmpeg::ContentLightLevel LightLevelOf(EntryReader& reader,
                                                     const Value& entry) {
  using Nits = base::quantity::Nits<std::uint16_t>;
  constexpr std::uint64_t kLargest = std::numeric_limits<std::uint16_t>::max();
  return {
      .max_content_light_level = Nits(static_cast<std::uint16_t>(
          reader.Unsigned(entry, "max_cll_nits", 0, kLargest))),
      .max_frame_average_light_level = Nits(static_cast<std::uint16_t>(
          reader.Unsigned(entry, "max_fall_nits", 0, kLargest))),
  };
}

// The figures of the movie `name`, whose entry is `entry`, in the file at
// `path`. Fails with kInvalidArgument, naming the movie and the first field
// that is missing or of another kind.
std::expected<EncodedMovie, Error> MovieOf(std::string name, const Value& entry,
                                           const std::filesystem::path& path) {
  constexpr std::uint64_t kCount = std::numeric_limits<std::uint32_t>::max();
  constexpr std::uint64_t kPixels = std::numeric_limits<std::int32_t>::max();
  constexpr std::uint64_t kBytes = std::numeric_limits<std::uint64_t>::max();
  EntryReader reader;
  EncodedMovie movie{
      .name = std::move(name),
      .product = reader.Text(entry, "product"),
      .layer = reader.Text(entry, "layer"),
      .frames = base::quantity::FrameCount(static_cast<std::uint32_t>(
          reader.Unsigned(entry, "frames", 0, kCount))),
      .first_frame =
          base::quantity::TimeCode(reader.Number(entry, "first_frame")),
      .last_frame =
          base::quantity::TimeCode(reader.Number(entry, "last_frame")),
      .unfinished = base::quantity::FrameCount(static_cast<std::uint32_t>(
          reader.Unsigned(entry, "unfinished_frames", 0, kCount))),
      .frame_rate = FrameRateOf(reader, entry),
      .size =
          {
              static_cast<std::int32_t>(
                  reader.Unsigned(entry, "width", 0, kPixels)),
              static_cast<std::int32_t>(
                  reader.Unsigned(entry, "height", 0, kPixels)),
          },
      .bytes =
          base::quantity::Bytes(reader.Unsigned(entry, "bytes", 0, kBytes)),
      .light_level = LightLevelOf(reader, entry),
      .time = std::chrono::duration<double>(reader.Number(entry, "seconds")),
      .encoded_at = reader.Time(entry, "encoded_at"),
  };
  if (reader.refused().has_value()) {
    return std::unexpected(Refused(
        path, std::format("has an entry '{}' whose '{}' is missing or of "
                          "another kind",
                          movie.name, *reader.refused())));
  }
  return movie;
}

// Reads the whole of the file at `path`. None when there is no file. Fails
// with kUnavailable, naming the file, when it cannot be read.
std::expected<std::optional<std::string>, Error> ReadText(
    const std::filesystem::path& path) {
  std::error_code error;
  const bool exists = std::filesystem::exists(path, error);
  if (error != std::error_code()) {
    return std::unexpected(CannotRead(path, error.message()));
  }
  if (!exists) {
    return std::nullopt;
  }
  std::ifstream file(path, std::ios::binary);
  std::string text(std::istreambuf_iterator<char>(file), {});
  if (!file.good() && !file.eof()) {
    return std::unexpected(CannotRead(path, "the read failed"));
  }
  return text;
}

// The movies of `report`, the object of the file at `path`. Fails with
// kInvalidArgument, naming the file, when its schema is not
// kEncodeStatsSchema or an entry is refused.
std::expected<std::vector<EncodedMovie>, Error> MoviesOf(
    const Value& report, const std::filesystem::path& path) {
  const Value* const schema = Find(report, "schema");
  const auto* const version =
      schema == nullptr ? nullptr : std::get_if<std::uint64_t>(&schema->data());
  if (version == nullptr || *version != kEncodeStatsSchema) {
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
    auto movie = MovieOf(member.name, member.value, path);
    if (!movie.has_value()) {
      return std::unexpected(movie.error());
    }
    read.push_back(*std::move(movie));
  }
  return read;
}

}  // namespace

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
      .encoded_at = std::chrono::floor<std::chrono::seconds>(when),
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
  const std::filesystem::path path = settings / kEncodeStatsFile;
  auto text = base::bridge::json::Serialize(Object{
      {.name = "schema", .value = kEncodeStatsSchema},
      {.name = "movies", .value = MoviesObject(movies)},
  });
  if (!text.has_value()) {
    return std::unexpected(
        CannotWrite(path, text.error().message(), text.error().code()));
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
  const std::filesystem::path path = settings / kEncodeStatsFile;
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
