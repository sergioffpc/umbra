// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's log: the messages the libraries report, each at a level and from
// a component, through the sink installed at run time. Core reports what
// happens; the app presents it
// (docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md), as
// docs/adr/0002-cli-diagnostics-on-stderr.md says the user sees it.
//
// A filter (LogFilter) holds the least severe level enabled for each
// component. A message whose level is enabled reaches the sink as it was
// logged, unformatted, with its level, component and source line; the
// UMBRA_LOG_* macros format their message only when its level is enabled.
// With no sink installed, as for a library used without the app or in a
// test, no level is enabled: nothing is formatted, and nothing is written.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <source_location>
#include <string_view>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core {

// The level of a message, from the most to the least severe. A threshold
// enables its level and the more severe ones.
enum class LogLevel : std::uint8_t {
  // The error umbra gives up on, before it exits.
  kFatal,
  // A failure umbra reports and goes on from.
  kError,
  // Something the user may want to fix, such as an input umbra ignores.
  kWarning,
  // Progress and results of note for the user.
  kInfo,
  // Detail for a developer.
  kDebug,
  // Per-frame or per-call detail; compiled only in debug builds.
  kTrace,
};

// The part of umbra, or the library, a message comes from.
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
  // A coordinator and its render nodes: how they find each other by mDNS, their
  // connections and their handshake.
  kCluster,
  // FFmpeg, and libaom through it: the encoding of movies.
  kFfmpeg,
};

// The number of LogComponent enumerators, which index LogFilter's array;
// it changes with them.
inline constexpr std::size_t kLogComponentCount = 13;

// The name of a level, as the user reads it ("warning").
[[nodiscard]] std::string_view LogLevelName(LogLevel level);

// The name of a component, as the user reads it ("gpu").
[[nodiscard]] std::string_view LogComponentName(LogComponent component);

// Whether trace messages exist in this build: only debug builds have them.
[[nodiscard]] bool IsTraceCompiled();

// The threshold of every component: the least severe level it enables.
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

// Where a message comes from: a source file, relative to the repository, and
// a line in it.
struct LogOrigin {
  // The source file ("src/device/gpu/module.cc"): the build maps the
  // repository's path away. The view must outlive the call it is passed to,
  // as std::source_location's string literal does.
  std::string_view file;
  // The line, from 1; 0 when unknown.
  std::uint32_t line = 0;
};

// Where the messages of enabled levels go, installed at run time
// (SetLogSink): the app's presentation, or a test's record.
class LogSink {
 public:
  LogSink() = default;
  LogSink(const LogSink&) = delete;
  LogSink& operator=(const LogSink&) = delete;
  LogSink(LogSink&&) = delete;
  LogSink& operator=(LogSink&&) = delete;
  virtual ~LogSink() = default;

  // Takes `message`, logged at `level` from `component` at `origin`, as it
  // was logged: unformatted, with the newlines it has. Called from any
  // thread, several at once.
  virtual void Write(LogLevel level, LogComponent component,
                     std::string_view message, LogOrigin origin) = 0;
};

// Sets the thresholds every message is checked against; info for every
// component until it is called. Any thread may call it.
void SetLogFilter(const LogFilter& filter);

// Installs `sink`, or none when null: enabled messages go to it from now
// on. The sink must outlive every log call that may read it. Call it at
// startup, before other threads log.
void SetLogSink(LogSink* UMBRA_NULLABLE sink);

// Whether a message of `level` from `component` is enabled: a sink is
// installed, and the filter enables the level. One comparison and two
// relaxed loads, so a caller may ask before making a costly message.
[[nodiscard]] bool IsLogEnabled(LogComponent component, LogLevel level);

// Hands `message` to the sink when its level is enabled; a trace message
// names `origin`. For callers that already have the message, such as the
// libraries' log callbacks and the GPU module; code that formats one uses
// the UMBRA_LOG_* macros.
void LogAt(LogLevel level, LogComponent component, std::string_view message,
           LogOrigin origin);

// LogAt, from the caller's line.
inline void Log(
    LogLevel level, LogComponent component, std::string_view message,
    std::source_location location = std::source_location::current()) {
  LogAt(level, component, message,
        {.file = location.file_name(), .line = location.line()});
}

}  // namespace umbra::core

// Logs a std::format message at a level, from a component, given by the
// names of their enumerators: UMBRA_LOG_INFO(kGpu, "{} GPUs", count). The
// arguments are not evaluated when the level is disabled.
// NOLINTBEGIN(cppcoreguidelines-macro-usage): a function would format its
// arguments even when the level is disabled.
#define UMBRA_LOG_AT(level, component, ...)                            \
  (::umbra::core::IsLogEnabled(::umbra::core::LogComponent::component, \
                               ::umbra::core::LogLevel::level)         \
       ? ::umbra::core::Log(::umbra::core::LogLevel::level,            \
                            ::umbra::core::LogComponent::component,    \
                            std::format(__VA_ARGS__))                  \
       : void())

// UMBRA_LOG_AT at each level but kFatal, which its few callers log with
// Log.
#define UMBRA_LOG_ERROR(component, ...) \
  UMBRA_LOG_AT(kError, component, __VA_ARGS__)
#define UMBRA_LOG_WARNING(component, ...) \
  UMBRA_LOG_AT(kWarning, component, __VA_ARGS__)
#define UMBRA_LOG_INFO(component, ...) \
  UMBRA_LOG_AT(kInfo, component, __VA_ARGS__)
#define UMBRA_LOG_DEBUG(component, ...) \
  UMBRA_LOG_AT(kDebug, component, __VA_ARGS__)

// Trace messages are type-checked in every build but exist only in debug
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
