// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the file of figures of `umbra denoise` is joined, written and read. What
// it holds, and why a command checks it before the replace, is in
// include/umbra/denoise/denoise_stats.h.
//
// Joining the file, at most kTries times:
// 1. Read the file's text, which may be absent, and its entries.
// 2. Join the command's results into the entries.
// 3. Write the text of the joined entries to `<name>.<process>.tmp` beside the
//    file, and close it.
// 4. Read the file's text again. If it is not the text of step 1, remove the
//    temporary file and start again.
// 5. Rename the temporary file to the file's name. Inside one directory,
//    rename(2) replaces the name in one step (POSIX).
// If a step fails, the temporary file is removed.
//
// The check compares the text of the file, which is small: a few dozen bytes
// per frame. Two texts that are the same hold the same entries, so a command
// that wrote what was there already changes nothing that this one would lose.
//
// Reading the file checks its schema first, then each entry. A field that is
// missing, or of another kind, refuses the whole file, since a script that
// wrote it is not umbra.

#include "umbra/denoise/denoise_stats.h"

#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/metric/report_json.h"
#include "umbra/denoise/denoise.h"
#include "umbra/denoise/denoise_plan.h"

namespace umbra::denoise {
namespace {

using ::umbra::base::bridge::json::Array;
using ::umbra::base::bridge::json::Find;
using ::umbra::base::bridge::json::Object;
using ::umbra::base::bridge::json::Value;
using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::quantity::TimeCode;

// How many times a command reads and joins the file before it gives up.
constexpr int kTries = 16;

// Whether `left` comes before `right` in the file: by product, then by
// frame, the default time first.
bool IsBefore(const DenoisedFrame& left, const DenoisedFrame& right) {
  if (left.product != right.product) {
    return left.product < right.product;
  }
  return left.time_code < right.time_code;
}

// Whether `frame` and `result` are of the same product and frame.
bool IsSameFrame(const DenoisedFrame& frame, const FrameResult& result) {
  return frame.product == result.product && frame.time_code == result.time_code;
}

// The entry of `frame`.
Value EntryOf(const DenoisedFrame& frame) {
  return Object{
      {.name = "product", .value = frame.product},
      {.name = "frame", .value = contract::metric::TimeCodeOf(frame.time_code)},
      {
          .name = "device",
          .value = contract::metric::DeviceKindName(frame.device),
      },
      {.name = "seconds", .value = frame.time.count()},
      {.name = "unfinished", .value = frame.state == FrameState::kUnfinished},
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

// The error that refuses the file at `path`, for `cause`.
Error Refused(const std::filesystem::path& path, std::string_view cause) {
  return {ErrorCode::kInvalidArgument,
          std::format("the stats file '{}' {}", path.string(), cause)};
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

// Reads the fields of an entry, each once. A field that is missing, or of
// another kind, gives a value that stands in for it, and the reader keeps the
// name of the first such field. The entry is then refused, and the values are
// not used.
class EntryReader {
 public:
  // The entry whose fields the reader reads.
  explicit EntryReader(const Value& entry) : entry_(&entry) {}

  // The member `name` as text. It stands in with an empty text.
  std::string Text(std::string_view name) {
    const Value* const value = Find(*entry_, name);
    const auto* const text =
        value == nullptr ? nullptr : std::get_if<std::string>(&value->data());
    if (text == nullptr) {
      Refuse(name);
      return {};
    }
    return *text;
  }

  // The member `name` as a number, which may be an integer, or none when it
  // is null. It stands in with none.
  std::optional<double> NumberOrNull(std::string_view name) {
    const Value* const value = Find(*entry_, name);
    if (value != nullptr) {
      if (std::holds_alternative<std::nullptr_t>(value->data())) {
        return std::nullopt;
      }
      if (const auto number = NumberOf(*value); number.has_value()) {
        return number;
      }
    }
    Refuse(name);
    return std::nullopt;
  }

  // The member `name` as a number, which may be an integer. It stands in
  // with 0.
  double Number(std::string_view name) {
    const Value* const value = Find(*entry_, name);
    const auto number = value == nullptr ? std::nullopt : NumberOf(*value);
    if (!number.has_value()) {
      Refuse(name);
    }
    return number.value_or(0.0);
  }

  // The member `name` as a kind of device, as DeviceKindName writes it. It
  // stands in with the CPU.
  contract::metric::DeviceKind Device(std::string_view name) {
    const auto kind = contract::metric::DeviceKindOfName(Text(name));
    if (!kind.has_value()) {
      Refuse(name);
    }
    return kind.value_or(contract::metric::DeviceKind::kCpu);
  }

  // The member `name` as true or false. It stands in with false.
  bool IsTrue(std::string_view name) {
    const Value* const value = Find(*entry_, name);
    const auto* const boolean =
        value == nullptr ? nullptr : std::get_if<bool>(&value->data());
    if (boolean == nullptr) {
      Refuse(name);
      return false;
    }
    return *boolean;
  }

  // The name of the first field refused, or none.
  [[nodiscard]] const std::optional<std::string>& refused() const {
    return refused_;
  }

 private:
  // The number that `value` holds, an integer or not, or none.
  static std::optional<double> NumberOf(const Value& value) {
    if (const auto* const whole = std::get_if<std::uint64_t>(&value.data())) {
      return static_cast<double>(*whole);
    }
    if (const auto* const whole = std::get_if<std::int64_t>(&value.data())) {
      return static_cast<double>(*whole);
    }
    if (const auto* const number = std::get_if<double>(&value.data())) {
      return *number;
    }
    return std::nullopt;
  }

  // Notes `name` as refused, unless a field before it is.
  void Refuse(std::string_view name) {
    if (!refused_.has_value()) {
      refused_ = std::string(name);
    }
  }

  // See the constructor. It outlives the reader.
  const Value* entry_;
  // See refused().
  std::optional<std::string> refused_;
};

// The figures of `entry`, in the file at `path`. Fails with
// kInvalidArgument, naming the first field that is missing or of another
// kind.
std::expected<DenoisedFrame, Error> FrameEntryOf(
    const Value& entry, const std::filesystem::path& path) {
  EntryReader reader(entry);
  DenoisedFrame frame{
      .product = reader.Text("product"),
      .time_code = reader.NumberOrNull("frame").transform(
          [](double value) { return TimeCode(value); }),
      .device = reader.Device("device"),
      .time = std::chrono::duration<double>(reader.Number("seconds")),
      .state = reader.IsTrue("unfinished") ? FrameState::kUnfinished
                                           : FrameState::kFinished,
  };
  if (reader.refused().has_value()) {
    return std::unexpected(Refused(
        path, std::format("has an entry whose '{}' is missing or of another "
                          "kind",
                          *reader.refused())));
  }
  return frame;
}

// The member `name` of `object`, of the type `Held`, or null.
template <typename Held>
const Held* UMBRA_NULLABLE MemberOf(const Value& object,
                                    std::string_view name) {
  const Value* const value = Find(object, name);
  return value == nullptr ? nullptr : std::get_if<Held>(&value->data());
}

// The entries of the text `text` of the file at `path`. Fails with
// kInvalidArgument, naming the file, when it is not JSON, its schema is not
// kDenoiseStatsSchema or an entry is refused.
std::expected<std::vector<DenoisedFrame>, Error> FramesOf(
    std::string_view text, const std::filesystem::path& path) {
  const auto report = base::bridge::json::Parse(text);
  if (!report.has_value()) {
    return std::unexpected(Refused(
        path, std::format("is not JSON: {}", report.error().message())));
  }
  const auto* const version = MemberOf<std::uint64_t>(*report, "schema");
  if (version == nullptr || *version != kDenoiseStatsSchema) {
    return std::unexpected(
        Refused(path, std::format("is not of schema {}", kDenoiseStatsSchema)));
  }
  const auto* const entries = MemberOf<Array>(*report, "frames");
  if (entries == nullptr) {
    return std::unexpected(Refused(path, "has no array 'frames'"));
  }
  std::vector<DenoisedFrame> frames;
  frames.reserve(entries->size());
  for (const Value& entry : *entries) {
    auto frame = FrameEntryOf(entry, path);
    if (!frame.has_value()) {
      return std::unexpected(frame.error());
    }
    frames.push_back(*std::move(frame));
  }
  return frames;
}

// The text of the file that holds `frames`, with its line break.
std::expected<std::string, Error> TextOf(std::span<const DenoisedFrame> frames,
                                         const std::filesystem::path& path) {
  auto text = base::bridge::json::Serialize(Object{
      {.name = "schema", .value = kDenoiseStatsSchema},
      {.name = "frames", .value = DenoisedFramesArray(frames)},
  });
  if (!text.has_value()) {
    return std::unexpected(
        CannotWrite(path, text.error().message(), text.error().code()));
  }
  text->push_back('\n');
  return *std::move(text);
}

// What one try of an update ended with.
enum class Try : std::uint8_t {
  // The file is replaced.
  kReplaced,
  // The file changed since it was read: the update tries again.
  kChanged,
};

// Writes `text` to `temporary`, checks that the file at `path` still holds
// `read`, and renames `temporary` over it. Fails with kUnavailable when a
// file cannot be read or written. `temporary` is gone on return.
std::expected<Try, Error> Replace(const DenoiseStatsUpdate& update,
                                  const std::filesystem::path& path,
                                  const std::optional<std::string>& read,
                                  std::string_view text) {
  std::filesystem::path temporary = path;
  temporary += std::format(".{}.tmp", ::getpid());
  std::error_code error;
  if (auto written = WriteText(temporary, text); !written.has_value()) {
    std::filesystem::remove(temporary, error);
    return std::unexpected(written.error());
  }
  if (update.before_check) {
    update.before_check();
  }
  const auto now = ReadText(path);
  if (!now.has_value() || *now != read) {
    std::filesystem::remove(temporary, error);
    if (!now.has_value()) {
      return std::unexpected(now.error());
    }
    return Try::kChanged;
  }
  std::filesystem::rename(temporary, path, error);
  if (error != std::error_code()) {
    std::filesystem::remove(temporary, error);
    return std::unexpected(CannotWrite(path, error.message()));
  }
  return Try::kReplaced;
}

// One try of `update` on the file at `path`. Fails as UpdateDenoiseStats
// does.
std::expected<Try, Error> TryUpdate(const DenoiseStatsUpdate& update,
                                    const std::filesystem::path& path) {
  const auto read = ReadText(path);
  if (!read.has_value()) {
    return std::unexpected(read.error());
  }
  std::vector<DenoisedFrame> frames;
  if (read->has_value()) {
    auto held = FramesOf(**read, path);
    if (!held.has_value()) {
      return std::unexpected(held.error());
    }
    frames = *std::move(held);
  }
  const auto text = TextOf(JoinDenoised(frames, update.results), path);
  if (!text.has_value()) {
    return std::unexpected(text.error());
  }
  return Replace(update, path, *read, *text);
}

}  // namespace

std::vector<DenoisedFrame> JoinDenoised(std::span<const DenoisedFrame> frames,
                                        std::span<const FrameResult> results) {
  std::vector<DenoisedFrame> joined;
  joined.reserve(frames.size() + results.size());
  for (const DenoisedFrame& frame : frames) {
    const bool is_taken =
        std::ranges::any_of(results, [&frame](const FrameResult& result) {
          return IsSameFrame(frame, result);
        });
    if (!is_taken) {
      joined.push_back(frame);
    }
  }
  for (const FrameResult& result : results) {
    if (result.outcome == FrameOutcome::kDenoised) {
      joined.push_back({
          .product = result.product,
          .time_code = result.time_code,
          .device = result.device,
          .time = result.time,
          .state = result.state,
      });
    }
  }
  std::ranges::stable_sort(joined, IsBefore);
  return joined;
}

Value DenoisedFramesArray(std::span<const DenoisedFrame> frames) {
  Array entries;
  entries.reserve(frames.size());
  for (const DenoisedFrame& frame : frames) {
    entries.push_back(EntryOf(frame));
  }
  return entries;
}

std::expected<void, Error> UpdateDenoiseStats(
    const DenoiseStatsUpdate& update) {
  const std::filesystem::path path = update.settings / kDenoiseStatsFile;
  for (int attempt = 0; attempt < kTries; ++attempt) {
    const auto tried = TryUpdate(update, path);
    if (!tried.has_value()) {
      return std::unexpected(tried.error());
    }
    if (*tried == Try::kReplaced) {
      return {};
    }
  }
  return std::unexpected(CannotWrite(
      path, std::format("it changed before each of {} replaces", kTries)));
}

std::expected<std::optional<std::vector<DenoisedFrame>>, Error>
ReadDenoiseStats(const std::filesystem::path& settings) {
  const std::filesystem::path path = settings / kDenoiseStatsFile;
  const auto text = ReadText(path);
  if (!text.has_value()) {
    return std::unexpected(text.error());
  }
  if (!text->has_value()) {
    return std::nullopt;
  }
  auto frames = FramesOf(**text, path);
  if (!frames.has_value()) {
    return std::unexpected(frames.error());
  }
  return *std::move(frames);
}

}  // namespace umbra::denoise
