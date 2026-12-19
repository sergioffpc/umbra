// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's log: the names of levels and components, the filter, and the
// process-wide state that every log call reads. What reaches the sink is
// in include/umbra/base/diagnostic/log.h.
//
// 1. SetLogFilter stores every component's threshold in a relaxed atomic.
//    SetLogSink stores the sink in an atomic, with release. Every log call
//    reads them without a lock.
// 2. IsLogEnabled checks that a sink is installed. Then it checks the level
//    against the component's threshold.
// 3. LogAt hands an enabled message to the sink, with no prefix.

#include "umbra/base/diagnostic/log.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <string_view>

#include "umbra/base/core/safety.h"

namespace umbra::base::diagnostic {
namespace {

// The name of each component, indexed by LogComponent.
constexpr std::array<std::string_view, kLogComponentCount> kComponentNames = {
    "core", "gpu",    "usd",    "osl",  "oiio",    "ocio",   "vdb",
    "osd",  "embree", "device", "oidn", "cluster", "ffmpeg",
};

// The index of `component` in the arrays indexed by component.
constexpr std::size_t Index(LogComponent component) {
  return static_cast<std::size_t>(component);
}

// The thresholds and the sink that every log call reads. Only SetLogFilter
// and SetLogSink write them, at startup. The thresholds order nothing, so
// they are relaxed. SetLogSink publishes the sink with release. LogAt reads
// it with acquire before the call, so the call sees the sink whole.
struct LoggingState {
  // The least severe level enabled from each component. Info until
  // SetLogFilter.
  std::array<std::atomic<LogLevel>, kLogComponentCount> thresholds{};
  // The sink that enabled messages go to. None until SetLogSink.
  std::atomic<LogSink*> sink{nullptr};

  // Info for every component, and no sink.
  LoggingState() {
    for (auto& threshold : thresholds) {
      threshold.store(LogLevel::kInfo, std::memory_order_relaxed);
    }
  }
};

// The process's one LoggingState. It is made on first use, so a log during
// static initialization finds it ready.
LoggingState& State() {
  static LoggingState state;
  return state;
}

}  // namespace

std::string_view LogLevelName(LogLevel level) {
  switch (level) {
    case LogLevel::kFatal:
      return "fatal";
    case LogLevel::kError:
      return "error";
    case LogLevel::kWarning:
      return "warning";
    case LogLevel::kInfo:
      return "info";
    case LogLevel::kDebug:
      return "debug";
    case LogLevel::kTrace:
      return "trace";
  }
  // Only for a value outside the enumerators.
  return "unknown";
}

std::string_view LogComponentName(LogComponent component) {
  return kComponentNames.at(Index(component));
}

bool IsTraceCompiled() {
#ifdef NDEBUG
  return false;
#else
  return true;
#endif
}

LogFilter::LogFilter(LogLevel threshold) { thresholds_.fill(threshold); }

LogLevel LogFilter::threshold(LogComponent component) const {
  return thresholds_.at(Index(component));
}

void LogFilter::SetThreshold(LogLevel threshold) {
  thresholds_.fill(threshold);
}

void LogFilter::SetThreshold(LogComponent component, LogLevel threshold) {
  thresholds_.at(Index(component)) = threshold;
}

void SetLogFilter(const LogFilter& filter) {
  LoggingState& state = State();
  for (std::size_t index = 0; index < kLogComponentCount; ++index) {
    state.thresholds.at(index).store(
        filter.threshold(static_cast<LogComponent>(index)),
        std::memory_order_relaxed);
  }
}

void SetLogSink(LogSink* UMBRA_NULLABLE sink) {
  State().sink.store(sink, std::memory_order_release);
}

bool IsLogEnabled(LogComponent component, LogLevel level) {
  const LoggingState& state = State();
  return state.sink.load(std::memory_order_relaxed) != nullptr &&
         level <= state.thresholds.at(Index(component))
                      .load(std::memory_order_relaxed);
}

void LogAt(LogLevel level, LogComponent component, std::string_view message,
           LogOrigin origin) {
  if (!IsLogEnabled(component, level)) {
    return;
  }
  if (LogSink* const sink = State().sink.load(std::memory_order_acquire);
      sink != nullptr) {
    sink->Write(level, component, message, origin);
  }
}

}  // namespace umbra::base::diagnostic
