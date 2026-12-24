// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The sinks that tests install to see what umbra's libraries report. A library
// hands its messages and its progress to a sink, and writes nothing itself
// (include/umbra/base/diagnostic/log.h,
// include/umbra/base/diagnostic/progress.h). So a test that checks what a
// library said does not read stderr. It installs one of these sinks for as long
// as it runs:
//
// - LogCapture keeps the messages that the libraries log;
// - ProgressCapture keeps the events of their phases, and their notices;
// - LogToStderr writes the messages on stderr, for a test whose child process
//   has to say why it ends.

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/progress.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::diagnostic::testing {

// One message a library logged, as the sink received it.
struct LoggedMessage {
  // The message's level.
  LogLevel level = LogLevel::kInfo;
  // The component the message came from.
  LogComponent component = LogComponent::kCore;
  // The message as logged: no prefix, and the newlines it had.
  std::string message;
  // The source file the message was logged from, as LogOrigin gives it.
  std::string file;
  // The line the message was logged from.
  std::uint32_t line = 0;
};

// Records, as the log's sink, every message logged during its life. It
// uses the thresholds that `filter` sets. Once destroyed, it puts back the
// default thresholds and no sink. Messages may come from any thread.
class LogCapture final : public LogSink {
 public:
  // Records every component at info, umbra's default.
  LogCapture() : LogCapture(LogFilter()) {}
  // Records the messages `filter` enables, from now on.
  explicit LogCapture(const LogFilter& filter);
  LogCapture(const LogCapture&) = delete;
  LogCapture& operator=(const LogCapture&) = delete;
  LogCapture(LogCapture&&) = delete;
  LogCapture& operator=(LogCapture&&) = delete;
  ~LogCapture() override;

  void Write(LogLevel level, LogComponent component, std::string_view message,
             LogOrigin origin) override;

  // Every message logged so far, in order.
  [[nodiscard]] std::vector<LoggedMessage> Messages() const;
  // The messages logged so far, in order, each ended by a newline. A test
  // searches this text for a line.
  [[nodiscard]] std::string Text() const;
  // The messages logged so far at `level`, in the form Text() gives.
  [[nodiscard]] std::string TextAt(LogLevel level) const;
  // How many messages are logged at `level`.
  [[nodiscard]] std::size_t CountAt(LogLevel level) const;
  // Whether a message holding `text` is logged before `patience` runs out.
  // It looks again every few milliseconds.
  [[nodiscard]] bool HasLoggedWithin(std::string_view text,
                                     std::chrono::milliseconds patience) const;

 private:
  // `message`, ended by a newline. Adds none when it already ends in one.
  [[nodiscard]] static std::string Line(std::string_view message);

  // Guards messages_, which any thread may append to.
  mutable std::mutex mutex_;
  // The messages logged, in order.
  std::vector<LoggedMessage> messages_ UMBRA_GUARDED_BY(mutex_);
};

// Writes on stderr every message logged during its life, one write each,
// with no prefix. It uses the thresholds that `filter` sets. Once
// destroyed, it puts back the default thresholds and no sink.
//
// It serves a death test: a test that runs code in a child process, and
// expects the child to end. The parent cannot see the child's memory, but it
// reads the child's stderr. So the messages that say why the child ends go
// there.
class LogToStderr final : public LogSink {
 public:
  // Writes every component at info.
  LogToStderr() : LogToStderr(LogFilter()) {}
  // Writes the messages `filter` enables, from now on.
  explicit LogToStderr(const LogFilter& filter);
  LogToStderr(const LogToStderr&) = delete;
  LogToStderr& operator=(const LogToStderr&) = delete;
  LogToStderr(LogToStderr&&) = delete;
  LogToStderr& operator=(LogToStderr&&) = delete;
  ~LogToStderr() override;

  void Write(LogLevel level, LogComponent component, std::string_view message,
             LogOrigin origin) override;
};

// One event that a ProgressCapture saw. The capture keeps events in order.
struct ProgressEvent {
  // The sink's method that received the event.
  enum class Kind : std::uint8_t {
    // ProgressSink::Began.
    kBegan,
    // ProgressSink::Finished.
    kFinished,
    // ProgressSink::Failed.
    kFailed,
    // ProgressSink::Stopped.
    kStopped,
    // ProgressSink::Noticed.
    kNotice,
  };
  // Which method received the event.
  Kind kind = Kind::kBegan;
  // The phase's name. For a notice, the notice itself, which is empty when
  // the notice was taken away.
  std::string text;
  // For kFinished, the time the phase reported. Zero otherwise.
  std::chrono::duration<double> time{};
  // The work the phase had done at the event, as Done() read it. Zero for
  // a notice.
  std::uint64_t done = 0;
  // For kFinished, the phase's sizes, each "<value> <noun>". A count is
  // its number, and bytes are written with their unit. Empty otherwise.
  std::vector<std::string> sizes;
  // For kStopped, why the phase stopped. Empty otherwise.
  std::optional<PhaseStop> stop;
};

// Records, as the progress sink, the events of every phase and every
// notice during its life. Once destroyed, it puts back no sink. A phase
// does not outlive it. Events may come from any thread.
class ProgressCapture final : public ProgressSink {
 public:
  ProgressCapture();
  ProgressCapture(const ProgressCapture&) = delete;
  ProgressCapture& operator=(const ProgressCapture&) = delete;
  ProgressCapture(ProgressCapture&&) = delete;
  ProgressCapture& operator=(ProgressCapture&&) = delete;
  ~ProgressCapture() override;

  void Began(const ProgressPhase& phase) override;
  void Finished(const ProgressPhase& phase, std::chrono::duration<double> time,
                std::span<const PhaseSize> sizes) override;
  void Failed(const ProgressPhase& phase) override;
  void Stopped(const ProgressPhase& phase, PhaseStop why) override;
  void Noticed(std::string_view notice) override;

  // Every event so far, in order.
  [[nodiscard]] std::vector<ProgressEvent> Events() const;
  // The notices set so far, in order. An empty notice marks where a notice
  // was taken away.
  [[nodiscard]] std::vector<std::string> Notices() const;
  // Whether `notice` is set before `patience` runs out. It looks again
  // every few milliseconds.
  [[nodiscard]] bool HasNoticedWithin(std::string_view notice,
                                      std::chrono::milliseconds patience) const;

 private:
  // Appends `event`.
  void Record(ProgressEvent event);

  // Guards events_, which any thread may append to.
  mutable std::mutex mutex_;
  // The events, in order.
  std::vector<ProgressEvent> events_ UMBRA_GUARDED_BY(mutex_);
};

}  // namespace umbra::base::diagnostic::testing

UMBRA_ASSUME_NONNULL_END
