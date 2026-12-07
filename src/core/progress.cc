// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A phase's progress line: a timer thread per phase reads the phase's two
// relaxed counters and draws or writes the line; the threads doing the work
// only add to a counter. What the lines look like: see
// include/umbra/core/progress.h.
//
// 1. The constructor reads where progress goes and, unless it is hidden,
//    starts the timer thread.
// 2. Every 100 ms the timer thread shows the line: on a terminal it redraws
//    it in place, otherwise it writes a line when the work reaches a further
//    tenth of the total, below 100%.
// 3. Finish or Fail stops the timer thread, which wakes at once through its
//    stop token, and writes the phase's last line. Finish reads the clock
//    first, so that the time it gives excludes the writing of the line.
//
// A phase whose line is ProgressLine::kNone is shown nowhere, as when
// progress is hidden: it starts no timer thread, and costs its two reads of
// the clock. One whose line is ProgressLine::kLater starts its timer thread
// in ShowLine instead of its constructor, so that its line follows the one
// shown; it counts its work and its time from its construction all along.

#include "umbra/core/progress.h"

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

#include "stderr_output.h"
#include "umbra/core/number_format.h"
#include "umbra/core/thread_setup.h"

namespace umbra::core {
namespace {

// How often the line is drawn on a terminal, and how often the work is
// checked for the next 10% otherwise.
constexpr std::chrono::milliseconds kInterval{100};
// The percentage of all the work.
constexpr std::uint64_t kPercent = 100;
// The lines a phase writes off a terminal: one at every 10%.
constexpr std::uint64_t kStepsPerPhase = 10;

// The percent of `total` that `done` is, rounded down, so that 100% means
// all of it.
std::uint64_t Percent(std::uint64_t done, std::uint64_t total) {
  if (done >= total) {
    return kPercent;
  }
  const auto percent = static_cast<std::uint64_t>(
      static_cast<double>(done) * static_cast<double>(kPercent) /
      static_cast<double>(total));
  // The rounding of a double may still reach 100 just below the total.
  return std::min(percent, kPercent - 1);
}

}  // namespace

void ConfigureProgress(ProgressDisplay display) {
  using Output = ProgressPhase::Output;
  Output output = Output::kHidden;
  if (display == ProgressDisplay::kShown) {
    output = isatty(STDERR_FILENO) == 1 ? Output::kTerminal : Output::kLines;
  }
  ProgressPhase::ConfiguredOutput().store(output, std::memory_order_relaxed);
}

bool IsProgressLineDrawn() {
  return ProgressPhase::ConfiguredOutput().load(std::memory_order_relaxed) ==
         ProgressPhase::Output::kTerminal;
}

void SetProgressSuffix(std::string_view suffix) {
  if (!IsProgressLineDrawn()) {
    return;
  }
  internal::SetProgressSuffix(suffix);
}

// Made on first use, hidden until ConfigureProgress.
std::atomic<ProgressPhase::Output>& ProgressPhase::ConfiguredOutput() {
  static std::atomic<Output> output{Output::kHidden};
  return output;
}

ProgressPhase::ProgressPhase(std::string_view name, std::string_view unit,
                             ProgressRate rate)
    : ProgressPhase(name, unit, kUnknownTotal, rate) {}

ProgressPhase::ProgressPhase(std::string_view name, std::string_view unit,
                             std::uint64_t total, ProgressRate rate,
                             ProgressLine line)
    : name_(name),
      unit_(unit),
      rate_(rate),
      output_(line == ProgressLine::kNone
                  ? Output::kHidden
                  : ConfiguredOutput().load(std::memory_order_relaxed)),
      line_(line),
      start_(std::chrono::steady_clock::now()),
      total_(total) {
  if (output_ == Output::kHidden || line_ == ProgressLine::kLater) {
    return;
  }
  timer_ = std::jthread([this](const std::stop_token& stop) { Run(stop); });
}

void ProgressPhase::ShowLine() {
  if (output_ == Output::kHidden || line_ != ProgressLine::kLater ||
      state_ == State::kEnded || timer_.joinable()) {
    return;
  }
  timer_ = std::jthread([this](const std::stop_token& stop) { Run(stop); });
}

ProgressPhase::~ProgressPhase() {
  if (state_ == State::kRunning) {
    Fail();
  }
}

std::string ProgressPhase::Status(std::uint64_t done,
                                  std::uint64_t total) const {
  if (total == kUnknownTotal) {
    return std::format("{}: {} {}", name_, FormatCount(done), unit_);
  }
  const std::uint64_t shown = std::min(done, total);
  return std::format("{}: {:3}% ({}/{} {})", name_, Percent(shown, total),
                     FormatCount(shown), FormatCount(total), unit_);
}

std::string ProgressPhase::RunningLine(ProgressRate rate) const {
  const std::uint64_t done = done_.load(std::memory_order_relaxed);
  const std::uint64_t total = total_.load(std::memory_order_relaxed);
  std::string line = Status(done, total);
  const std::chrono::duration<double> elapsed =
      std::chrono::steady_clock::now() - start_;
  if (rate == ProgressRate::kHidden || done == 0 || elapsed.count() <= 0.0) {
    return line;
  }
  // The mean rate since the phase began, and the time left at that rate.
  const double per_second = static_cast<double>(done) / elapsed.count();
  line += " | " + FormatRate(per_second, unit_);
  if (total != kUnknownTotal && done < total) {
    const double left = static_cast<double>(total - done) / per_second;
    line += ", ETA " + FormatDuration(std::chrono::duration<double>(left));
  }
  return line;
}

void ProgressPhase::Run(const std::stop_token& stop) {
  // A thread of umbra's own, so it sets the state every thread runs with.
  ConfigureThread("progress");
  // A condition variable that nothing notifies: its wait sleeps kInterval,
  // and ends early when the stop token is triggered.
  std::mutex mutex;
  std::condition_variable_any wake;
  std::unique_lock lock(mutex);
  while (!stop.stop_requested()) {
    Show();
    wake.wait_for(lock, stop, kInterval, [] { return false; });
  }
}

void ProgressPhase::Show() {
  if (output_ == Output::kTerminal) {
    internal::DrawProgressLine(RunningLine(rate_));
    return;
  }
  const std::uint64_t total = total_.load(std::memory_order_relaxed);
  if (total == kUnknownTotal) {
    return;
  }
  const std::uint64_t done = done_.load(std::memory_order_relaxed);
  const std::uint64_t tenths = Percent(done, total) / kStepsPerPhase;
  // The 100% line is the "done." line.
  if (tenths > written_tenths_ && tenths < kStepsPerPhase) {
    written_tenths_ = tenths;
    internal::WriteAboveProgressLine(RunningLine(ProgressRate::kHidden) + "\n");
  }
}

void ProgressPhase::End(std::string_view line) {
  state_ = State::kEnded;
  if (output_ == Output::kHidden) {
    return;
  }
  // A phase of ProgressLine::kLater that ends before its line was shown has
  // no timer thread, and writes its last line only.
  if (timer_.joinable()) {
    timer_.request_stop();
    timer_.join();
  }
  if (output_ == Output::kTerminal) {
    internal::EndProgressLine(line);
  } else {
    internal::WriteAboveProgressLine(std::string(line) + "\n");
  }
}

std::uint64_t ProgressPhase::Work() const {
  const std::uint64_t total = total_.load(std::memory_order_relaxed);
  return total == kUnknownTotal ? done_.load(std::memory_order_relaxed) : total;
}

std::chrono::duration<double> ProgressPhase::Finish(
    std::initializer_list<PhaseSize> sizes) {
  return FinishAt(std::chrono::steady_clock::now(), sizes);
}

std::chrono::duration<double> ProgressPhase::FinishAt(
    std::chrono::steady_clock::time_point end,
    std::initializer_list<PhaseSize> sizes) {
  if (state_ == State::kEnded) {
    return elapsed_;
  }
  elapsed_ = end - start_;
  if (output_ == Output::kHidden) {
    state_ = State::kEnded;
    return elapsed_;
  }
  // A finished phase did all its work: shown as total/total, or as the
  // count when it never knew a total.
  const std::uint64_t all = Work();
  std::string line =
      std::format("{}, {}", Status(all, all), FormatDuration(elapsed_));
  for (const PhaseSize& size : sizes) {
    line += std::format(", {}", size.unit == SizeUnit::kBytes
                                    ? FormatBytes(size.value)
                                    : FormatCount(size.value));
    if (!size.noun.empty()) {
      line += std::format(" {}", size.noun);
    }
  }
  End(line + ", done.");
  return elapsed_;
}

void ProgressPhase::Fail() {
  if (state_ == State::kEnded) {
    return;
  }
  End(RunningLine(ProgressRate::kHidden) + ", failed.");
}

}  // namespace umbra::core
