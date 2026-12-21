// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The sinks that tests capture the libraries' diagnostics with. Their
// contract is in tests/base/diagnostic/diagnostics_capture.h.
//
// 1. Construction installs the sink. Destruction installs no sink again.
//    The log sinks also set the filter, and put back the default.
// 2. LogToStderr writes each message whole. It retries an interrupted
//    write.
// 3. Every event appends one record under the mutex.
// 4. The waits look again every few milliseconds. They stop when the text
//    shows or the patience runs out.

#include "diagnostics_capture.h"

#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <format>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/quantity/quantity_format.h"

namespace umbra::base::diagnostic::testing {
namespace {

// How long a wait sleeps between two looks.
constexpr std::chrono::milliseconds kLookInterval{5};

// Whether `found` holds before `patience` runs out. It asks again every
// kLookInterval.
template <typename Found>
bool HoldsWithin(Found found, std::chrono::milliseconds patience) {
  const auto end = std::chrono::steady_clock::now() + patience;
  while (!found()) {
    if (std::chrono::steady_clock::now() > end) {
      return false;
    }
    std::this_thread::sleep_for(kLookInterval);
  }
  return true;
}

}  // namespace

LogCapture::LogCapture(const LogFilter& filter) {
  SetLogFilter(filter);
  SetLogSink(this);
}

LogCapture::~LogCapture() {
  SetLogSink(nullptr);
  SetLogFilter(LogFilter());
}

void LogCapture::Write(LogLevel level, LogComponent component,
                       std::string_view message, LogOrigin origin) {
  const std::scoped_lock lock(mutex_);
  messages_.push_back({.level = level,
                       .component = component,
                       .message = std::string(message),
                       .file = std::string(origin.file),
                       .line = origin.line});
}

std::vector<LoggedMessage> LogCapture::Messages() const {
  const std::scoped_lock lock(mutex_);
  return messages_;
}

std::string LogCapture::Text() const {
  std::string text;
  for (const LoggedMessage& logged : Messages()) {
    text += Line(logged.message);
  }
  return text;
}

std::string LogCapture::TextAt(LogLevel level) const {
  std::string text;
  for (const LoggedMessage& logged : Messages()) {
    if (logged.level == level) {
      text += Line(logged.message);
    }
  }
  return text;
}

std::string LogCapture::Line(std::string_view message) {
  std::string line(message);
  if (!line.ends_with('\n')) {
    line += '\n';
  }
  return line;
}

std::size_t LogCapture::CountAt(LogLevel level) const {
  const std::scoped_lock lock(mutex_);
  return static_cast<std::size_t>(std::ranges::count(
      messages_, level, [](const LoggedMessage& m) { return m.level; }));
}

bool LogCapture::HasLoggedWithin(std::string_view text,
                                 std::chrono::milliseconds patience) const {
  return HoldsWithin([&] { return Text().contains(text); }, patience);
}

LogToStderr::LogToStderr(const LogFilter& filter) {
  SetLogFilter(filter);
  SetLogSink(this);
}

LogToStderr::~LogToStderr() {
  SetLogSink(nullptr);
  SetLogFilter(LogFilter());
}

void LogToStderr::Write(LogLevel /*level*/, LogComponent /*component*/,
                        std::string_view message, LogOrigin /*origin*/) {
  std::string line(message);
  if (!line.ends_with('\n')) {
    line += '\n';
  }
  std::string_view left = line;
  while (!left.empty()) {
    const auto written = write(STDERR_FILENO, left.data(), left.size());
    if (written < 0 && errno == EINTR) {
      continue;
    }
    if (written <= 0) {
      return;
    }
    left.remove_prefix(static_cast<std::size_t>(written));
  }
}

ProgressCapture::ProgressCapture() { SetProgressSink(this); }

ProgressCapture::~ProgressCapture() { SetProgressSink(nullptr); }

void ProgressCapture::Began(const ProgressPhase& phase) {
  Record({.kind = ProgressEvent::Kind::kBegan,
          .text = std::string(phase.name()),
          .done = phase.Done(),
          .sizes = {},
          .stop = std::nullopt});
}

void ProgressCapture::Finished(const ProgressPhase& phase,
                               std::chrono::duration<double> time,
                               std::span<const PhaseSize> sizes) {
  std::vector<std::string> shown;
  for (const PhaseSize& size : sizes) {
    shown.push_back(std::visit(
        [&size](const auto& value) {
          return std::format("{} {}", value, size.noun);
        },
        size.value));
  }
  Record({.kind = ProgressEvent::Kind::kFinished,
          .text = std::string(phase.name()),
          .time = time,
          .done = phase.Done(),
          .sizes = std::move(shown),
          .stop = std::nullopt});
}

void ProgressCapture::Failed(const ProgressPhase& phase) {
  Record({.kind = ProgressEvent::Kind::kFailed,
          .text = std::string(phase.name()),
          .done = phase.Done(),
          .sizes = {},
          .stop = std::nullopt});
}

void ProgressCapture::Stopped(const ProgressPhase& phase, PhaseStop why) {
  Record({.kind = ProgressEvent::Kind::kStopped,
          .text = std::string(phase.name()),
          .done = phase.Done(),
          .sizes = {},
          .stop = why});
}

void ProgressCapture::Noticed(std::string_view notice) {
  Record({.kind = ProgressEvent::Kind::kNotice,
          .text = std::string(notice),
          .time = {},
          .done = 0,
          .sizes = {},
          .stop = std::nullopt});
}

std::vector<ProgressEvent> ProgressCapture::Events() const {
  const std::scoped_lock lock(mutex_);
  return events_;
}

std::vector<std::string> ProgressCapture::Notices() const {
  std::vector<std::string> notices;
  for (const ProgressEvent& event : Events()) {
    if (event.kind == ProgressEvent::Kind::kNotice) {
      notices.push_back(event.text);
    }
  }
  return notices;
}

bool ProgressCapture::HasNoticedWithin(
    std::string_view notice, std::chrono::milliseconds patience) const {
  return HoldsWithin([&] { return std::ranges::contains(Notices(), notice); },
                     patience);
}

void ProgressCapture::Record(ProgressEvent event) {
  const std::scoped_lock lock(mutex_);
  events_.push_back(std::move(event));
}

}  // namespace umbra::base::diagnostic::testing
