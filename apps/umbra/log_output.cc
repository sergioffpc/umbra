// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's log output: the UMBRA_LOG parser, the format of the lines, and the
// sink that writes them. See apps/umbra/log_output.h for what a line looks like
// and which levels show.
//
// 1. Parsing. ParseLogSettings splits UMBRA_LOG at commas. Each entry has up to
//    three parts. The level is always there, and the other two are optional:
//
//      gpu=trace:/tmp/gpu.log      <component>=<level>:<destination>
//
//    It checks each entry, and applies the entries in order onto the settings.
// 2. Installing. InstallLogging installs the sink with every component on
//    stderr. ConfigureLogging does more:
//    a. It opens each distinct destination once.
//    b. It stores each component's file descriptor in the sink's relaxed
//       atomics. Every message reads them without a lock.
//    c. It sets the log's thresholds, and installs the sink.
// 3. Writing. The sink gets each message that the log's filter let through:
//    a. For a trace line, it takes the time of day.
//    b. It formats every line of the message with its prefix.
//    c. It writes all the lines in one write. Debug and trace go to the
//       component's destination. The other levels go to stderr, above the
//       progress line.

#include "log_output.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "stderr_output.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/word_list.h"

namespace umbra::diagnostics {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::diagnostic::kLogComponentCount;
using ::umbra::base::diagnostic::LogComponent;
using ::umbra::base::diagnostic::LogLevel;
using ::umbra::base::diagnostic::LogOrigin;

// The levels that UMBRA_LOG enables. The other levels show by default.
constexpr std::array<LogLevel, 2> kLevels = {
    LogLevel::kDebug,
    LogLevel::kTrace,
};

// The column where the message of a trace line starts, after its time and
// origin.
constexpr std::size_t kTraceMessageColumn = 40;

// The index of `component` in the per-component arrays.
constexpr std::size_t Index(LogComponent component) {
  return static_cast<std::size_t>(component);
}

// The level that a setting names. Only debug and trace, the levels that
// UMBRA_LOG enables, parse; any other name gives nothing.
std::optional<LogLevel> ParseLevel(std::string_view name) {
  const auto* const found =
      std::ranges::find(kLevels, name, base::diagnostic::LogLevelName);
  if (found == kLevels.end()) {
    return std::nullopt;
  }
  return *found;
}

// The component that a setting names by its LogComponentName, or nothing.
std::optional<LogComponent> ParseComponent(std::string_view name) {
  for (std::size_t index = 0; index < kLogComponentCount; ++index) {
    const auto component = static_cast<LogComponent>(index);
    if (base::diagnostic::LogComponentName(component) == name) {
      return component;
    }
  }
  return std::nullopt;
}

// The components that a setting may name, as "core, gpu, ... and <the
// last>". The list reads LogComponentName, so the error and ParseComponent
// cannot drift apart.
std::string ComponentList() {
  std::vector<std::string_view> names;
  names.reserve(kLogComponentCount);
  for (std::size_t index = 0; index < kLogComponentCount; ++index) {
    names.push_back(
        base::diagnostic::LogComponentName(static_cast<LogComponent>(index)));
  }
  return base::diagnostic::WordList(names);
}

// The error for an entry that UMBRA_LOG rejects. It quotes the entry and
// says why.
Error BadEntry(std::string_view entry, std::string_view reason) {
  return {ErrorCode::kInvalidArgument,
          std::format("invalid log filter entry '{}': {}", entry, reason)};
}

// Whether UMBRA_LOG accepts `destination`: a file descriptor from 2 to 9,
// or an absolute path.
bool IsDestination(std::string_view destination) {
  return (destination.size() == 1 && destination.front() >= '2' &&
          destination.front() <= '9') ||
         destination.starts_with('/');
}

// One entry of UMBRA_LOG, split into its parts. For example,
// "gpu=trace:/tmp/x" splits into "gpu", "trace" and "/tmp/x".
struct Entry {
  // The text before '=', unchecked. It is absent for an entry of every
  // component.
  std::optional<std::string_view> component;
  // The text between '=' and ':', unchecked.
  std::string_view level;
  // The text after ':', unchecked. It is absent when the entry names no
  // destination.
  std::optional<std::string_view> destination;
};

// Splits an entry at its first '=' and at the first ':' after it. The parts
// view into `entry`. It checks nothing.
Entry SplitEntry(std::string_view entry) {
  Entry split;
  if (const std::size_t equals = entry.find('=');
      equals != std::string_view::npos) {
    split.component = entry.substr(0, equals);
    entry.remove_prefix(equals + 1);
  }
  const std::size_t colon = entry.find(':');
  split.level = entry.substr(0, colon);
  if (colon != std::string_view::npos) {
    split.destination = entry.substr(colon + 1);
  }
  return split;
}

// Applies a parsed entry's level and destination onto `settings`. They
// apply to `component`, or to every component when it is absent.
void Apply(const Entry& entry, LogLevel level,
           std::optional<LogComponent> component, LogSettings& settings) {
  if (component.has_value()) {
    settings.SetThreshold(*component, level);
  } else {
    settings.SetThreshold(level);
  }
  if (!entry.destination.has_value()) {
    return;
  }
  if (component.has_value()) {
    settings.SetDestination(*component, *entry.destination);
  } else {
    settings.SetDestination(*entry.destination);
  }
}

// Applies one entry of UMBRA_LOG onto `settings`, such as "debug",
// "gpu=trace" or "gpu=trace:3". An empty entry changes nothing. Fails with
// kInvalidArgument when UMBRA_LOG does not know the level, the destination
// or the component.
std::expected<void, Error> ApplyEntry(std::string_view entry,
                                      LogSettings& settings) {
  if (entry.empty()) {
    return {};
  }
  const Entry split = SplitEntry(entry);
  const std::optional<LogLevel> level = ParseLevel(split.level);
  if (!level.has_value()) {
    return std::unexpected(BadEntry(entry, "levels are debug and trace"));
  }
  if (split.destination.has_value() && !IsDestination(*split.destination)) {
    return std::unexpected(
        BadEntry(entry,
                 "destinations are a file descriptor from 2 to 9 or an "
                 "absolute path"));
  }
  const std::optional<LogComponent> component =
      split.component.and_then(ParseComponent);
  if (split.component.has_value() && !component.has_value()) {
    return std::unexpected(
        BadEntry(entry, std::format("components are {}", ComponentList())));
  }
  Apply(split, *level, component, settings);
  return {};
}

// The file descriptor of a destination. It is one of:
// - stderr, when the destination is empty;
// - the descriptor that the destination names;
// - a file opened for appending, created with mode 0644, closed on exec.
// Fails with kUnavailable when the file cannot be opened.
std::expected<int, Error> OpenDestination(std::string_view destination) {
  if (destination.empty()) {
    return STDERR_FILENO;
  }
  if (!destination.starts_with('/')) {
    // IsDestination has checked that it is one digit from 2 to 9.
    return destination.front() - '0';
  }
  const std::string path(destination);
  constexpr int kMode = 0644;
  constexpr int kFlags = O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): open is variadic.
  const int file = open(path.c_str(), kFlags, kMode);
  if (file < 0) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("cannot open the log file '{}': {}", path,
                          std::generic_category().message(errno))));
  }
  return file;
}

// The prefix of every line of a message, by level:
// - info: none, because info is for the user;
// - fatal errors, errors and warnings: the level's name, as "fatal: ";
// - debug: the level and the component, as "debug: gpu: ";
// - trace: the time and the origin first, as
//   "12:34:56.789012 src/device/gpu/module.cc:161 trace: gpu: ".
std::string LinePrefix(LogLevel level, LogComponent component,
                       std::string_view time, LogOrigin origin) {
  if (level == LogLevel::kInfo) {
    return {};
  }
  if (level < LogLevel::kInfo) {
    return std::format("{}: ", base::diagnostic::LogLevelName(level));
  }
  std::string prefix;
  if (level == LogLevel::kTrace) {
    prefix = std::format("{} {}:{} ", time, origin.file, origin.line);
    // Pads to the column so that the messages of trace lines align. A
    // longer origin pushes its message right, and is not cut.
    prefix.resize(std::max(prefix.size(), kTraceMessageColumn), ' ');
  }
  std::format_to(std::back_inserter(prefix),
                 "{}: {}: ", base::diagnostic::LogLevelName(level),
                 base::diagnostic::LogComponentName(component));
  return prefix;
}

// `message` as diagnostics lines. Each line of the message gets the prefix
// of LinePrefix and ends with a newline. A trailing newline of the message
// adds no empty line.
std::string FormatLogLines(LogLevel level, LogComponent component,
                           std::string_view message, std::string_view time,
                           LogOrigin origin) {
  const std::string prefix = LinePrefix(level, component, time, origin);
  // A trailing newline ends the last line rather than starting an empty one.
  if (message.ends_with('\n')) {
    message.remove_suffix(1);
  }
  std::string lines;
  while (true) {
    const std::size_t newline = message.find('\n');
    std::format_to(std::back_inserter(lines), "{}{}\n", prefix,
                   message.substr(0, newline));
    if (newline == std::string_view::npos) {
      return lines;
    }
    message.remove_prefix(newline + 1);
  }
}

// The local time of day to the microsecond, as "12:34:56.789012". It is
// dashes when the clock cannot be read.
std::string TimeOfDay() {
  std::timespec now{};
  if (std::timespec_get(&now, TIME_UTC) == 0) {
    return "--:--:--.------";
  }
  std::tm local{};
  localtime_r(&now.tv_sec, &local);
  constexpr std::int64_t kNanosecondsPerMicrosecond = 1000;
  return std::format("{:02}:{:02}:{:02}.{:06}", local.tm_hour, local.tm_min,
                     local.tm_sec,
                     std::int64_t{now.tv_nsec} / kNanosecondsPerMicrosecond);
}

// The sink of umbra's log. It formats each message as lines and writes them in
// one write, so the lines of concurrent messages do not interleave.
class StderrLog final : public base::diagnostic::LogSink {
 public:
  // Sends every component's debug and trace messages to stderr.
  StderrLog() {
    for (auto& output : outputs_) {
      output.store(STDERR_FILENO, std::memory_order_relaxed);
    }
  }

  // Sends `component`'s debug and trace messages to `output` from this call
  // on.
  void SetOutput(LogComponent component, int output) {
    outputs_.at(Index(component)).store(output, std::memory_order_relaxed);
  }

  void Write(LogLevel level, LogComponent component, std::string_view message,
             LogOrigin origin) override {
    const std::string time =
        level == LogLevel::kTrace ? TimeOfDay() : std::string();
    // Only debug and trace lines go where UMBRA_LOG sends them.
    const int output =
        level >= LogLevel::kDebug
            ? outputs_.at(Index(component)).load(std::memory_order_relaxed)
            : STDERR_FILENO;
    const std::string lines =
        FormatLogLines(level, component, message, time, origin);
    // On stderr, the lines go above the progress line, if one is shown.
    if (output == STDERR_FILENO) {
      WriteAboveProgressLine(lines);
    } else {
      WriteAll(output, lines);
    }
  }

 private:
  // The file descriptor for each component's debug and trace messages,
  // indexed by LogComponent. Only the setup functions write it, and every
  // message reads it, so relaxed order is enough. Files opened for it stay
  // open until exit.
  std::array<std::atomic<int>, kLogComponentCount> outputs_{};
};

// The process's one StderrLog, made on first use. It outlives every log
// call, as the log requires of its sink.
StderrLog& Sink() {
  static StderrLog sink;
  return sink;
}

}  // namespace

LogSettings::LogSettings(LogLevel threshold) : filter_(threshold) {}

std::string_view LogSettings::destination(LogComponent component) const {
  return destinations_.at(Index(component));
}

void LogSettings::SetThreshold(LogLevel threshold) {
  filter_.SetThreshold(threshold);
}

void LogSettings::SetThreshold(LogComponent component, LogLevel threshold) {
  filter_.SetThreshold(component, threshold);
}

void LogSettings::SetDestination(std::string_view destination) {
  destinations_.fill(std::string(destination));
}

void LogSettings::SetDestination(LogComponent component,
                                 std::string_view destination) {
  destinations_.at(Index(component)) = destination;
}

std::expected<LogSettings, Error> ParseLogSettings(std::string_view spec,
                                                   const LogSettings& base) {
  LogSettings settings = base;
  while (!spec.empty()) {
    const std::size_t comma = spec.find(',');
    const std::string_view entry = spec.substr(0, comma);
    if (auto applied = ApplyEntry(entry, settings); !applied.has_value()) {
      return std::unexpected(std::move(applied.error()));
    }
    spec = comma == std::string_view::npos ? std::string_view()
                                           : spec.substr(comma + 1);
  }
  return settings;
}

void InstallLogging() {
  StderrLog& sink = Sink();
  for (std::size_t index = 0; index < kLogComponentCount; ++index) {
    sink.SetOutput(static_cast<LogComponent>(index), STDERR_FILENO);
  }
  base::diagnostic::SetLogFilter(base::diagnostic::LogFilter());
  base::diagnostic::SetLogSink(&sink);
}

std::expected<void, Error> ConfigureLogging(const LogSettings& settings) {
  // Each file opens once, however many components write to it. Every file
  // opens before any is used, so a failure changes nothing.
  std::map<std::string, int, std::less<>> opened;
  std::array<int, kLogComponentCount> outputs{};
  for (std::size_t index = 0; index < kLogComponentCount; ++index) {
    const std::string_view destination =
        settings.destination(static_cast<LogComponent>(index));
    auto output =
        opened.contains(destination)
            ? std::expected<int, Error>(opened.find(destination)->second)
            : OpenDestination(destination);
    if (!output.has_value()) {
      return std::unexpected(std::move(output.error()));
    }
    opened.emplace(destination, *output);
    outputs.at(index) = *output;
  }
  StderrLog& sink = Sink();
  for (std::size_t index = 0; index < kLogComponentCount; ++index) {
    sink.SetOutput(static_cast<LogComponent>(index), outputs.at(index));
  }
  base::diagnostic::SetLogFilter(settings.filter());
  base::diagnostic::SetLogSink(&sink);
  return {};
}

}  // namespace umbra::diagnostics
