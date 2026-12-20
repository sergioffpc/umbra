// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's log: the messages the libraries report. Each message has a level
// and a component, and goes through the sink installed at run time. Core
// reports what happens, and the app presents it
// (docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md). What
// the user sees is in docs/adr/0002-cli-diagnostics-on-stderr.md.
//
// The filter. A filter (LogFilter) holds, for each component, the least
// severe level it enables.
//
// The sink. A message whose level is enabled reaches the sink as it was
// logged. It carries no prefix, and comes with its level, component and
// source line. The app's sink formats it for the user.
//
// The cost. The UMBRA_LOG_* macros format their message only when its
// level is enabled. With no sink installed, no level is enabled. That is
// the case for a library used without the app, or in a test. Then nothing
// is formatted, and nothing is written.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <source_location>
#include <string_view>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::diagnostic {

// The level of a message, from the most to the least severe. A threshold
// enables its own level and the more severe ones.
enum class LogLevel : std::uint8_t {
  // An error that umbra gives up on, before it exits.
  kFatal,
  // A failure that umbra reports and goes on from.
  kError,
  // Something the user may want to fix, such as an input umbra ignores.
  kWarning,
  // Progress and results of note for the user.
  kInfo,
  // Detail for a developer.
  kDebug,
  // Detail per frame or per call. Only debug builds compile it.
  kTrace,
};

// The part of umbra, or the library, that a message comes from.
enum class LogComponent : std::uint8_t {
  // umbra's own core and command line.
  kCore,
  // The GPU module: CUDA and OptiX.
  kGpu,
  // OpenUSD and Hydra, through the render delegate.
  kUsd,
  // Open Shading Language.
  kOsl,
  // OpenImageIO.
  kOiio,
  // OpenColorIO.
  kOcio,
  // OpenVDB.
  kVdb,
  // OpenSubdiv.
  kOsd,
  // Embree.
  kEmbree,
  // The render devices.
  kDevice,
  // Open Image Denoise.
  kOidn,
  // A coordinator node and its render nodes: how they find each other by mDNS,
  // their connections and their handshake.
  kCluster,
  // FFmpeg, and libaom through it: the encoding of movies.
  kFfmpeg,
};

// The number of LogComponent enumerators, which index LogFilter's array.
// It changes when they change.
inline constexpr std::size_t kLogComponentCount = 13;

// The name of a level, as the user reads it ("warning").
[[nodiscard]] std::string_view LogLevelName(LogLevel level);

// The name of a component, as the user reads it ("gpu").
[[nodiscard]] std::string_view LogComponentName(LogComponent component);

// Whether trace messages exist in this build. Only debug builds have them.
[[nodiscard]] bool IsTraceCompiled();

// The threshold of every component. A threshold is the least severe level
// that the component enables.
class LogFilter {
 public:
  // Every component at `threshold`.
  explicit LogFilter(LogLevel threshold = LogLevel::kInfo);

  // The least severe level enabled from `component`.
  [[nodiscard]] LogLevel threshold(LogComponent component) const;

  // Sets the threshold of every component.
  void SetThreshold(LogLevel threshold);
  // Sets the threshold of one component.
  void SetThreshold(LogComponent component, LogLevel threshold);

 private:
  // The threshold of each component, indexed by LogComponent.
  std::array<LogLevel, kLogComponentCount> thresholds_{};
};

// Where a message comes from: a source file, relative to the repository,
// and a line in it.
struct LogOrigin {
  // The source file ("src/device/gpu/module.cc"). The build maps the
  // repository's path away. The view outlives the call that takes it, as
  // std::source_location's string literal does.
  std::string_view file;
  // The line, counted from 1. Zero when unknown.
  std::uint32_t line = 0;
};

// Where the messages of enabled levels go. The sink is installed at run
// time (SetLogSink). It is the app's presentation, or a test's record.
class LogSink {
 public:
  LogSink() = default;
  LogSink(const LogSink&) = delete;
  LogSink& operator=(const LogSink&) = delete;
  LogSink(LogSink&&) = delete;
  LogSink& operator=(LogSink&&) = delete;
  virtual ~LogSink() = default;

  // Takes `message`, logged at `level` from `component` at `origin`. The
  // message is as it was logged: no prefix, with the newlines it has. Any
  // thread calls this, several at once.
  virtual void Write(LogLevel level, LogComponent component,
                     std::string_view message, LogOrigin origin) = 0;
};

// Sets the thresholds that every message is checked against. Until it is
// called, every component is at info. Any thread may call it.
void SetLogFilter(const LogFilter& filter);

// Installs `sink`, or no sink when `sink` is null. Enabled messages go to
// it from now on. The sink outlives every log call that may read it. Call
// this at startup, before other threads log.
void SetLogSink(LogSink* UMBRA_NULLABLE sink);

// Whether a message of `level` from `component` is enabled. It is enabled
// when a sink is installed and the filter enables the level. The check is
// two relaxed loads and a comparison. So a caller may ask before it makes
// a costly message.
[[nodiscard]] bool IsLogEnabled(LogComponent component, LogLevel level);

// Hands `message` and `origin` to the sink when its level is enabled. The
// app's sink shows `origin` on trace lines only. LogAt suits callers that
// already have the message, such as the libraries' log callbacks and the
// GPU module. Code that formats a message uses the UMBRA_LOG_* macros.
void LogAt(LogLevel level, LogComponent component, std::string_view message,
           LogOrigin origin);

// Calls LogAt with the caller's source line as the origin.
inline void Log(
    LogLevel level, LogComponent component, std::string_view message,
    std::source_location location = std::source_location::current()) {
  LogAt(level, component, message,
        {.file = location.file_name(), .line = location.line()});
}

}  // namespace umbra::base::diagnostic

// Logs a std::format message at a level, from a component. The macro takes
// the names of their enumerators: UMBRA_LOG_INFO(kGpu, "{} GPUs", count).
// When the level is disabled, the arguments are not evaluated.
// NOLINTBEGIN(cppcoreguidelines-macro-usage): a function would format its
// arguments even when the level is disabled.
#define UMBRA_LOG_AT(level, component, ...)                      \
  (::umbra::base::diagnostic::IsLogEnabled(                      \
       ::umbra::base::diagnostic::LogComponent::component,       \
       ::umbra::base::diagnostic::LogLevel::level)               \
       ? ::umbra::base::diagnostic::Log(                         \
             ::umbra::base::diagnostic::LogLevel::level,         \
             ::umbra::base::diagnostic::LogComponent::component, \
             std::format(__VA_ARGS__))                           \
       : void())

// UMBRA_LOG_AT at each level but kFatal. The few fatal messages go through
// Log.
#define UMBRA_LOG_ERROR(component, ...) \
  UMBRA_LOG_AT(kError, component, __VA_ARGS__)
#define UMBRA_LOG_WARNING(component, ...) \
  UMBRA_LOG_AT(kWarning, component, __VA_ARGS__)
#define UMBRA_LOG_INFO(component, ...) \
  UMBRA_LOG_AT(kInfo, component, __VA_ARGS__)
#define UMBRA_LOG_DEBUG(component, ...) \
  UMBRA_LOG_AT(kDebug, component, __VA_ARGS__)

// Trace messages are type-checked in every build. They exist only in debug
// builds.
#ifdef NDEBUG
#define UMBRA_LOG_TRACE(component, ...) \
  (false ? UMBRA_LOG_AT(kTrace, component, __VA_ARGS__) : void())
#else
#define UMBRA_LOG_TRACE(component, ...) \
  UMBRA_LOG_AT(kTrace, component, __VA_ARGS__)
#endif
// NOLINTEND(cppcoreguidelines-macro-usage)

UMBRA_ASSUME_NONNULL_END
