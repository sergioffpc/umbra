// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's log: the messages in which umbra's libraries say what happens. This
// file owns what the log's filter and its sink are.
//
// The problem. A library of umbra notices things that a person may want to
// know, such as an input that it ignores. But the library cannot tell who is
// there to read them. A user wants a few lines on the terminal. A developer
// who looks for a mistake wants every detail, but only of one part of umbra. A
// test wants to check that a message was logged. And a message that nobody
// wants still has a cost: putting its text together allocates memory and takes
// time.
//
// The solution. The library hands every message to the log, and says two
// things about it:
//
// - its level: how severe it is, from a fatal error down to a trace of each
//   call (LogLevel);
// - its component: which part of umbra, or which library, it comes from
//   (LogComponent).
//
// The log then takes two steps. The filter decides whether anybody wants the
// message. The sink receives the messages that somebody wants:
//
//   message ──▶ filter ─┬─ enabled ───▶ its text is formatted ──▶ sink
//                       └─ disabled ──▶ nothing more happens
//
// The filter. The filter (LogFilter) holds one level for each component, the
// component's threshold. The threshold is the least severe level that the
// component still shows. For example, the GPU module is at debug, and every
// other component is at info. A debug message of the GPU module is then
// enabled. A debug message of the denoiser is disabled, because debug is less
// severe than info. A warning is enabled from both.
//
// The sink. The sink (LogSink) is an object that receives each enabled message,
// with its level, its component and the source line that logged it. The message
// arrives as it was logged, with no prefix. The sink decides what a person
// sees. umbra's libraries have no sink of their own. The program that uses them
// installs one as it starts:
//
// - the umbra command installs a sink that adds a prefix such as
//   "debug: gpu: ", and writes on stderr or to a file
//   (apps/umbra/log_output.h). docs/adr/0002-cli-diagnostics-on-stderr.md
//   says what the user sees;
// - a test installs a sink that keeps the messages, to look at them later.
//
// docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md gives the
// reasons for this split. When no sink is installed, every level of every
// component is disabled.
//
// The cost. The UMBRA_LOG_* macros ask the filter first. They format the
// message only when its level is enabled. So a disabled message costs the
// question, and no more.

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

// The level of a message: how severe it is, from the most to the least
// severe. A threshold enables its own level and the more severe ones.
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
  // Open PGL: the training of guiding fields.
  kPgl,
};

// The number of LogComponent enumerators, which index LogFilter's array.
// It changes when they change.
inline constexpr std::size_t kLogComponentCount = 14;

// The name of a level, as the user reads it ("warning").
[[nodiscard]] std::string_view LogLevelName(LogLevel level);

// The name of a component, as the user reads it ("gpu").
[[nodiscard]] std::string_view LogComponentName(LogComponent component);

// Whether trace messages exist in this build. Only debug builds have them.
[[nodiscard]] bool IsTraceCompiled();

// The threshold of every component: the least severe level that the
// component enables. See The filter, at the top of this file.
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
  // The source file ("src/device/gpu/module.cc"). The build removes the
  // path of the repository from its front. The text outlives the call that
  // takes the view, as std::source_location's string literal does.
  std::string_view file;
  // The line, counted from 1. Zero when unknown.
  std::uint32_t line = 0;
};

// Receives the enabled messages, and decides what becomes of them. The
// program installs its sink with SetLogSink. See The sink, at the top of this
// file.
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
// when a sink is installed and the filter enables the level. The check only
// reads two atomics, relaxed, and compares two levels. So a caller may ask
// before it gathers what a costly message needs.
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
// When the level is disabled, the arguments are not evaluated, so an argument
// must not do work that the program needs.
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

// Trace messages exist only in debug builds. A release build still checks
// their types, so a mistake in one fails every build, but it never logs them.
#ifdef NDEBUG
#define UMBRA_LOG_TRACE(component, ...) \
  (false ? UMBRA_LOG_AT(kTrace, component, __VA_ARGS__) : void())
#else
#define UMBRA_LOG_TRACE(component, ...) \
  UMBRA_LOG_AT(kTrace, component, __VA_ARGS__)
#endif
// NOLINTEND(cppcoreguidelines-macro-usage)

UMBRA_ASSUME_NONNULL_END
