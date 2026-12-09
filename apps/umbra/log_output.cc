// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's log output: the UMBRA_LOG parser, the formatting of lines, and
// the sink that writes them. What a line looks like and which levels show:
// see apps/umbra/log_output.h.
//
// 1. ParseLogSettings splits UMBRA_LOG at commas, and each entry into an
//    optional component (before '='), a level and an optional destination
//    (after ':'), which it checks and applies in order onto the settings.
// 2. InstallLogging installs the sink with every component on stderr.
//    ConfigureLogging opens each distinct destination once, stores every
//    component's file descriptor in the sink's relaxed atomics, which
//    every message reads without a lock, sets core's thresholds and
//    installs the sink.
// 3. The sink, given a message core enabled, takes the time of day for a
//    trace line, formats every line of the message with its prefix, and
//    writes them in one write: to the component's destination for debug
//    and trace, otherwise to stderr above the progress line.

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

#include "stderr_output.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"

namespace umbra::diagnostics {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;
using ::umbra::core::kLogComponentCount;
using ::umbra::core::LogComponent;
using ::umbra::core::LogLevel;
using ::umbra::core::LogOrigin;

// The levels UMBRA_LOG enables; the others are always shown.
constexpr std::array<LogLevel, 2> kLevels = {
    LogLevel::kDebug,
    LogLevel::kTrace,
};

// The column the message of a trace line starts at, after its time and
// origin.
constexpr std::size_t kTraceMessageColumn = 40;

// The index of `component` in the per-component arrays.
constexpr std::size_t Index(LogComponent component) {
  return static_cast<std::size_t>(component);
}

// The level a setting names: debug or trace only, the levels UMBRA_LOG
// enables; nothing for any other name.
std::optional<LogLevel> ParseLevel(std::string_view name) {
  const auto* const found =
      std::ranges::find(kLevels, name, core::LogLevelName);
  if (found == kLevels.end()) {
    return std::nullopt;
  }
  return *found;
}

// The component a setting names by its LogComponentName, or nothing.
std::optional<LogComponent> ParseComponent(std::string_view name) {
  for (std::size_t index = 0; index < kLogComponentCount; ++index) {
    const auto component = static_cast<LogComponent>(index);
    if (core::LogComponentName(component) == name) {
      return component;
    }
  }
  return std::nullopt;
}

// The components a setting may name, read from LogComponentName so that
// the error and ParseComponent cannot drift: "core, gpu, ... and <the
// last>".
std::string ComponentList() {
  std::string list;
  for (std::size_t index = 0; index < kLogComponentCount; ++index) {
    if (index > 0) {
      list += index + 1 == kLogComponentCount ? " and " : ", ";
    }
    list += core::LogComponentName(static_cast<LogComponent>(index));
  }
  return list;
}

// The error of a setting entry UMBRA_LOG rejects, quoting it and saying
// why.
Error BadEntry(std::string_view entry, std::string_view reason) {
  return {ErrorCode::kInvalidArgument,
          std::format("invalid log filter entry '{}': {}", entry, reason)};
}

// Whether `destination` is one UMBRA_LOG accepts: a file descriptor from 2
// to 9, or an absolute path.
bool IsDestination(std::string_view destination) {
  return (destination.size() == 1 && destination.front() >= '2' &&
          destination.front() <= '9') ||
         destination.starts_with('/');
}

// One entry of UMBRA_LOG, split: "gpu=trace:/tmp/x" is "gpu", "trace" and
// "/tmp/x".
struct Entry {
  // The text before '=', unchecked; none for an entry of every component.
  std::optional<std::string_view> component;
  // The text between '=' and ':', unchecked.
  std::string_view level;
  // The text after ':', unchecked; none when the entry names no destination.
  std::optional<std::string_view> destination;
};

// Splits an entry at its first '=' and the first ':' after it, viewing
// into `entry`; checks nothing.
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

// Applies a parsed entry's level and destination onto `settings`, for
// `component` or, without one, for every component.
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

// Applies one entry of UMBRA_LOG ("debug", "gpu=trace" or "gpu=trace:3")
// onto `settings`. An empty entry changes nothing. Fails with
// kInvalidArgument when the level, the destination or the component is not
// one UMBRA_LOG knows.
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

// The file descriptor of a destination: stderr when it is empty, the
// descriptor it names, or a file it opens for appending, created with mode
// 0644 and closed on exec. Fails with kUnavailable when the file cannot be
// opened.
std::expected<int, Error> OpenDestination(std::string_view destination) {
  if (destination.empty()) {
    return STDERR_FILENO;
  }
  if (!destination.starts_with('/')) {
    // IsDestination has checked it is a single digit from 2 to 9.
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

// The prefix of every line of a message: none for info, which is for the
// user; the level's name for fatal errors, errors and warnings ("fatal: ",
// "error: ", "warning: "); "debug: gpu: "; and for a trace line
// "12:34:56.789012 src/device/gpu/module.cc:161 trace: gpu: ".
std::string LinePrefix(LogLevel level, LogComponent component,
                       std::string_view time, LogOrigin origin) {
  if (level == LogLevel::kInfo) {
    return {};
  }
  if (level < LogLevel::kInfo) {
    return std::format("{}: ", core::LogLevelName(level));
  }
  std::string prefix;
  if (level == LogLevel::kTrace) {
    prefix = std::format("{} {}:{} ", time, origin.file, origin.line);
    // Pads to the column so that the messages of trace lines align; a longer
    // origin pushes its message right instead of being cut.
    prefix.resize(std::max(prefix.size(), kTraceMessageColumn), ' ');
  }
  std::format_to(std::back_inserter(prefix),
                 "{}: {}: ", core::LogLevelName(level),
                 core::LogComponentName(component));
  return prefix;
}

// `message` as diagnostics lines: each line of the message gets the prefix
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

// The local time of day, to the microsecond: "12:34:56.789012", or dashes
// when the clock cannot be read.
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

// The sink of core's log: formats each message as lines and writes them,
// with one write so that lines of concurrent messages do not interleave.
class StderrLog final : public core::LogSink {
 public:
  // Every component's debug and trace messages to stderr.
  StderrLog() {
    for (auto& output : outputs_) {
      output.store(STDERR_FILENO, std::memory_order_relaxed);
    }
  }

  // Sends `component`'s debug and trace messages to `output` from now on.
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
  // The file descriptor of each component's debug and trace messages,
  // indexed by LogComponent; written only by ConfigureLogging and read on
  // every message, so relaxed. Files opened for it stay open until exit.
  std::array<std::atomic<int>, kLogComponentCount> outputs_{};
};

// The process's one StderrLog, made on first use; it outlives every log
// call, as core requires of its sink.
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
  core::SetLogFilter(core::LogFilter());
  core::SetLogSink(&sink);
}

std::expected<void, Error> ConfigureLogging(const LogSettings& settings) {
  // Each file is opened once, however many components write to it, and
  // all of them before any is used, so that a failure changes nothing.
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
  core::SetLogFilter(settings.filter());
  core::SetLogSink(&sink);
  return {};
}

}  // namespace umbra::diagnostics
