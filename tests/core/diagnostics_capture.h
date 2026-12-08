// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The sinks the tests install to see what the libraries report: the
// messages they log (LogCapture) and the events of their phases and
// notices (ProgressCapture). Without a sink installed, core writes nothing
// (include/umbra/core/log.h, include/umbra/core/progress.h), so a test that
// checks what a library said installs one of these for its duration, in
// place of reading stderr.

#ifndef UMBRA_TESTS_CORE_DIAGNOSTICS_CAPTURE_H_
#define UMBRA_TESTS_CORE_DIAGNOSTICS_CAPTURE_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/log.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core::testing {

// One message a library logged, as the sink received it.
struct LoggedMessage {
  // Its level.
  LogLevel level = LogLevel::kInfo;
  // The component it came from.
  LogComponent component = LogComponent::kCore;
  // The message, unformatted: no prefix, and the newlines it had.
  std::string message;
  // The source file it was logged from, as LogOrigin gives it.
  std::string file;
  // The line it was logged from.
  std::uint32_t line = 0;
};

// Records every message logged from its construction to its destruction,
// as the log's sink, at the thresholds `filter` sets; puts back the default
// thresholds and no sink once destroyed. Messages may come from any
// thread.
class LogCapture final : public LogSink {
 public:
  // Every component at info, as umbra's default.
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
  // The messages logged so far, each ended by a newline, in order: what a
  // test searches for a line.
  [[nodiscard]] std::string Text() const;
  // The messages logged so far at `level`, as Text() gives them.
  [[nodiscard]] std::string TextAt(LogLevel level) const;
  // The messages logged at `level`.
  [[nodiscard]] std::size_t CountAt(LogLevel level) const;
  // Whether a message holding `text` is logged by the time `patience` has
  // passed, looking again every few milliseconds until it is.
  [[nodiscard]] bool HasLoggedWithin(std::string_view text,
                                     std::chrono::milliseconds patience) const;

 private:
  // `message`, ended by a newline.
  [[nodiscard]] static std::string Line(std::string_view message);

  // Guards messages_, which any thread may append to.
  mutable std::mutex mutex_;
  // What was logged, in order.
  std::vector<LoggedMessage> messages_ UMBRA_GUARDED_BY(mutex_);
};

// Writes every message logged from its construction to its destruction on
// stderr, unformatted, one write each, at the thresholds `filter` sets; puts
// back the default thresholds and no sink once destroyed. For a death test,
// whose child must say why it ends where the test's parent can read it.
class LogToStderr final : public LogSink {
 public:
  // Every component at info.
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

// What a ProgressCapture saw happen, in order.
struct ProgressEvent {
  // The sink's method that received it.
  enum class Kind : std::uint8_t {
    // ProgressSink::Began.
    kBegan,
    // ProgressSink::Finished.
    kFinished,
    // ProgressSink::Failed.
    kFailed,
    // ProgressSink::Noticed.
    kNotice,
  };
  // Which event it is.
  Kind kind = Kind::kBegan;
  // The phase's name; for a notice, the notice, empty when it was taken
  // away.
  std::string text;
  // For kFinished, the time the phase reported; zero otherwise.
  std::chrono::duration<double> time{};
  // The work the phase had done as the event came, as Done() read it; zero
  // for a notice.
  std::uint64_t done = 0;
  // For kFinished, its sizes, each "<value> <noun>"; empty otherwise.
  std::vector<std::string> sizes;
};

// Records the events of every phase begun, and every notice set, from its
// construction to its destruction, as the progress sink; puts back no sink
// once destroyed. A phase must not outlive it. Events may come from any
// thread.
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
  void Noticed(std::string_view notice) override;

  // Every event so far, in order.
  [[nodiscard]] std::vector<ProgressEvent> Events() const;
  // The notices set so far, in order, an empty one where a notice was
  // taken away.
  [[nodiscard]] std::vector<std::string> Notices() const;
  // Whether `notice` is set by the time `patience` has passed, looking
  // again every few milliseconds until it is.
  [[nodiscard]] bool HasNoticedWithin(std::string_view notice,
                                      std::chrono::milliseconds patience) const;

 private:
  // Appends `event`.
  void Record(ProgressEvent event);

  // Guards events_.
  mutable std::mutex mutex_;
  // What happened, in order.
  std::vector<ProgressEvent> events_ UMBRA_GUARDED_BY(mutex_);
};

}  // namespace umbra::core::testing

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_TESTS_CORE_DIAGNOSTICS_CAPTURE_H_
