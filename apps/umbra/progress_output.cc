// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's progress output: a timer thread per phase shown reads the
// phase's two relaxed counters and draws or writes its line; the threads
// doing the work only add to a counter. What the lines look like: see
// apps/umbra/progress_output.h.
//
// 1. ConfigureProgress reads whether stderr is a terminal and installs the
//    sink; when progress is hidden, the sink shows nothing but notices.
// 2. When core begins a phase, the sink starts the phase's timer thread.
//    Every 100 ms it shows the line: on a terminal it redraws it in place,
//    otherwise it writes a line when the work reaches a further tenth of
//    the total, below 100%.
// 3. When core ends the phase, finished or failed, the sink stops the
//    timer thread, which wakes at once through its stop token, and writes
//    the phase's last line. A phase core ends without having begun it, one
//    whose line was to show later, has no timer thread, and writes its last
//    line only.
// 4. A notice ends the line drawn in place, through the writer's suffix;
//    off a terminal or with progress hidden, a notice set where none was is
//    logged once, at info.

#include "progress_output.h"

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "stderr_output.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/core/thread_setup.h"

namespace umbra::diagnostics {
namespace {

using ::umbra::core::PhaseSize;
using ::umbra::core::ProgressPhase;
using ::umbra::core::ProgressRate;

// How often the line is drawn on a terminal, and how often the work is
// checked for the next 10% otherwise.
constexpr std::chrono::milliseconds kInterval{100};
// The percentage of all the work.
constexpr std::uint64_t kPercent = 100;
// The lines a phase writes off a terminal: one at every 10%.
constexpr std::uint64_t kStepsPerPhase = 10;

// Where phases are shown.
enum class Output : std::uint8_t {
  // Nowhere, as with -q: no line and no timer thread; a notice is still its
  // info line, which the log's filter decides on.
  kHidden,
  // On a terminal: one line, redrawn in place.
  kTerminal,
  // On a file or pipe: a line at every 10%.
  kLines,
};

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

// "<Phase>:  75% (9/12 <unit>)", or "<Phase>: 9 <unit>" without a total.
std::string Status(const ProgressPhase& phase, std::uint64_t done,
                   std::uint64_t total) {
  if (total == ProgressPhase::kUnknownTotal) {
    return std::format("{}: {} {}", phase.name(), core::FormatCount(done),
                       phase.unit());
  }
  const std::uint64_t shown = std::min(done, total);
  return std::format("{}: {:3}% ({}/{} {})", phase.name(),
                     Percent(shown, total), core::FormatCount(shown),
                     core::FormatCount(total), phase.unit());
}

// The line of a running phase, with the throughput and the time left when
// `rate` shows them.
std::string RunningLine(const ProgressPhase& phase, ProgressRate rate) {
  const std::uint64_t done = phase.Done();
  const std::uint64_t total = phase.Total();
  std::string line = Status(phase, done, total);
  const std::chrono::duration<double> elapsed =
      std::chrono::steady_clock::now() - phase.start();
  if (rate == ProgressRate::kHidden || done == 0 || elapsed.count() <= 0.0) {
    return line;
  }
  // The mean rate since the phase began, and the time left at that rate.
  const double per_second = static_cast<double>(done) / elapsed.count();
  line += " | " + core::FormatRate(per_second, phase.unit());
  if (total != ProgressPhase::kUnknownTotal && done < total) {
    const double left = static_cast<double>(total - done) / per_second;
    line +=
        ", ETA " + core::FormatDuration(std::chrono::duration<double>(left));
  }
  return line;
}

// The "done." line of a finished phase: it did all its work, so it shows
// total/total, or the count when it never knew a total, then its time and
// its sizes.
std::string FinishedLine(const ProgressPhase& phase,
                         std::chrono::duration<double> time,
                         std::span<const PhaseSize> sizes) {
  const std::uint64_t all = phase.Work();
  std::string line = std::format("{}, {}", Status(phase, all, all),
                                 core::FormatDuration(time));
  for (const PhaseSize& size : sizes) {
    line += std::format(", {}", size.unit == core::SizeUnit::kBytes
                                    ? core::FormatBytes(size.value)
                                    : core::FormatCount(size.value));
    if (!size.noun.empty()) {
      line += std::format(" {}", size.noun);
    }
  }
  return line + ", done.";
}

// The line of one phase while it is shown: its timer thread, from the
// construction to Stop.
class ShownPhase {
 public:
  // Starts showing `phase`'s line on `output`, which the phase outlives
  // until Stop.
  ShownPhase(const ProgressPhase& phase UMBRA_LIFETIMEBOUND, Output output)
      : phase_(phase), output_(output) {
    timer_ = std::jthread([this](const std::stop_token& stop) { Run(stop); });
  }
  ShownPhase(const ShownPhase&) = delete;
  ShownPhase& operator=(const ShownPhase&) = delete;
  ShownPhase(ShownPhase&&) = delete;
  ShownPhase& operator=(ShownPhase&&) = delete;
  ~ShownPhase() = default;

  // Stops the timer thread and waits for it: the phase is no longer read.
  void Stop() {
    timer_.request_stop();
    timer_.join();
  }

 private:
  // The timer thread: shows the line until it is stopped.
  void Run(const std::stop_token& stop) {
    // A thread of umbra's own, so it sets the state every thread runs with.
    core::ConfigureThread("progress");
    // A condition variable that nothing notifies: its wait sleeps
    // kInterval, and ends early when the stop token is triggered.
    std::mutex mutex;
    std::condition_variable_any wake;
    std::unique_lock lock(mutex);
    while (!stop.stop_requested()) {
      Show();
      wake.wait_for(lock, stop, kInterval, [] { return false; });
    }
  }

  // Shows the line once: draws it on a terminal, or writes it when the
  // work reaches a further 10% otherwise.
  void Show() {
    if (output_ == Output::kTerminal) {
      DrawProgressLine(RunningLine(phase_, phase_.rate()));
      return;
    }
    const std::uint64_t total = phase_.Total();
    if (total == ProgressPhase::kUnknownTotal) {
      return;
    }
    const std::uint64_t tenths = Percent(phase_.Done(), total) / kStepsPerPhase;
    // The 100% line is the "done." line.
    if (tenths > written_tenths_ && tenths < kStepsPerPhase) {
      written_tenths_ = tenths;
      WriteAboveProgressLine(RunningLine(phase_, ProgressRate::kHidden) + "\n");
    }
  }

  // The phase shown, which core keeps alive until it ends it.
  const ProgressPhase& phase_;
  // Where its line goes.
  Output output_;
  // The tenths of the total written off a terminal; the timer thread's own.
  std::uint64_t written_tenths_ = 0;
  // Started last, once the rest is initialized.
  std::jthread timer_;
};

// The sink of core's phases: the phases shown, each with its timer thread,
// and the notice on their line.
class StderrProgress final : public core::ProgressSink {
 public:
  // Shows phases on `output` from now on.
  void SetOutput(Output output) {
    output_.store(output, std::memory_order_relaxed);
  }

  // Whether the line is drawn in place, on a terminal.
  [[nodiscard]] bool IsLineDrawn() const {
    return output_.load(std::memory_order_relaxed) == Output::kTerminal;
  }

  void Began(const ProgressPhase& phase) override {
    if (output_.load(std::memory_order_relaxed) == Output::kHidden) {
      return;
    }
    auto shown = std::make_unique<ShownPhase>(
        phase, output_.load(std::memory_order_relaxed));
    const std::scoped_lock lock(mutex_);
    shown_.insert_or_assign(&phase, std::move(shown));
  }

  void Finished(const ProgressPhase& phase, std::chrono::duration<double> time,
                std::span<const PhaseSize> sizes) override {
    End(phase, FinishedLine(phase, time, sizes));
  }

  void Failed(const ProgressPhase& phase) override {
    End(phase, RunningLine(phase, ProgressRate::kHidden) + ", failed.");
  }

  void Noticed(std::string_view notice) override {
    if (IsLineDrawn()) {
      SetProgressSuffix(notice);
      return;
    }
    bool first = false;
    {
      const std::scoped_lock lock(mutex_);
      first = notice_.empty() && !notice.empty();
      notice_ = notice;
    }
    // Under the cluster's component, as the cancel's countdown was before
    // the app showed it: UMBRA_LOG=cluster=debug shows it even with -q.
    if (first) {
      UMBRA_LOG_INFO(kCluster, "{}", notice);
    }
  }

 private:
  // Stops showing `phase`, if it was shown, and writes its last line.
  void End(const ProgressPhase& phase, std::string_view line) {
    std::unique_ptr<ShownPhase> shown;
    {
      const std::scoped_lock lock(mutex_);
      if (const auto node = shown_.extract(&phase); !node.empty()) {
        shown = std::move(node.mapped());
      }
    }
    // Joined outside the lock, so that another phase may begin or end
    // meanwhile.
    if (shown != nullptr) {
      shown->Stop();
    }
    if (output_.load(std::memory_order_relaxed) == Output::kHidden) {
      return;
    }
    if (IsLineDrawn()) {
      EndProgressLine(line);
    } else {
      WriteAboveProgressLine(std::string(line) + "\n");
    }
  }

  // Where phases are shown, from ConfigureProgress.
  std::atomic<Output> output_{Output::kLines};
  // Guards shown_ and notice_.
  std::mutex mutex_;
  // The phases shown, by address: a phase is never moved, and core ends it
  // before it is destroyed.
  std::map<const ProgressPhase*, std::unique_ptr<ShownPhase>> shown_
      UMBRA_GUARDED_BY(mutex_);
  // The notice set last off a terminal; empty when none is.
  std::string notice_ UMBRA_GUARDED_BY(mutex_);
};

// The process's one StderrProgress, made on first use; it outlives every
// phase, as core requires of its sink.
StderrProgress& Sink() {
  static StderrProgress sink;
  return sink;
}

}  // namespace

void ConfigureProgress(ProgressDisplay display) {
  StderrProgress& sink = Sink();
  if (display == ProgressDisplay::kHidden) {
    sink.SetOutput(Output::kHidden);
  } else {
    sink.SetOutput(isatty(STDERR_FILENO) == 1 ? Output::kTerminal
                                              : Output::kLines);
  }
  core::SetProgressSink(&sink);
}

}  // namespace umbra::diagnostics
