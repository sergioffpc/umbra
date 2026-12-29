// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's progress output. The threads that do the work only add to a counter.
// Each phase shown has a timer thread, which reads the phase's counters of the
// work done and of the total, and draws or writes its line. See
// apps/umbra/progress_output.h for what the lines look like.
//
// 1. ConfigureProgress reads whether stderr is a terminal, and installs the
//    sink. When progress is hidden, the sink shows only notices.
// 2. When a library begins a phase, the sink starts the phase's timer thread.
//    Every 100 ms the thread shows the line:
//    a. On a terminal, it reads the machine's counters into the phase's window
//       of samples. Then it draws the line again in place, with the machine's
//       lines below it. The phase remembers which figures it marked, from one
//       redraw to the next.
//    b. Elsewhere, it writes a line when the work reaches a further tenth of
//       the total, below 100%.
// 3. When the library ends the phase, the sink stops the timer thread, which
//    wakes at once through its stop token. Then the sink writes the phase's
//    last line. A phase may end before its line was ever to show
//    (ProgressLine::kLater). Such a phase has no timer thread, and writes only
//    its last line.
// 4. On a terminal, a notice ends the line drawn in place, or is that line
// while
//    no phase draws one, through the writer's suffix (stderr_output.h). Off a
//    terminal or with progress hidden, a notice set where none was set is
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
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "figure_marks.h"
#include "machine_lines.h"
#include "stderr_output.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/machine/machine_sample.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/base/thread/thread_setup.h"

namespace umbra::diagnostics {
namespace {

using ::umbra::base::diagnostic::PhaseSize;
using ::umbra::base::diagnostic::PhaseStop;
using ::umbra::base::diagnostic::ProgressPhase;
using ::umbra::base::diagnostic::ProgressRate;

// How often the line is drawn on a terminal. Elsewhere, how often the work
// is checked for the next 10%.
constexpr std::chrono::milliseconds kInterval{100};
// The hundredths that stand for all the work.
constexpr std::uint64_t kAllDone = base::quantity::kHundredths;
// The lines that a phase writes off a terminal: one at every 10%.
constexpr std::uint64_t kStepsPerPhase = 10;
// How the name of a phase that renders a product begins: "Rendering
// cornell_box.exr".
constexpr std::string_view kRenderPhase = "Rendering ";

// Where phases are shown.
enum class Output : std::uint8_t {
  // Nowhere, as with -q. There is no line and no timer thread. A notice is
  // still an info line, and the log's filter decides whether it shows.
  kHidden,
  // On a terminal: one line, redrawn in place.
  kTerminal,
  // On a file or pipe: a line at every 10%.
  kLines,
};

// The hundredths of `total` that `done` is, rounded down. So 100% means all
// of the work is done.
std::uint64_t HundredthsDone(std::uint64_t done, std::uint64_t total) {
  if (done >= total) {
    return kAllDone;
  }
  const auto hundredths = static_cast<std::uint64_t>(
      static_cast<double>(done) * static_cast<double>(kAllDone) /
      static_cast<double>(total));
  // The rounding of a double may still reach 100 just below the total.
  return std::min(hundredths, kAllDone - 1);
}

// The status of a phase: "<Phase>:  75% (9/12 <unit>)", or
// "<Phase>: 9 <unit>" without a total, or "<Phase>" alone for a phase that
// counts no work.
std::string Status(const ProgressPhase& phase, std::uint64_t done,
                   std::uint64_t total) {
  if (phase.unit().empty()) {
    return std::string(phase.name());
  }
  if (total == ProgressPhase::kUnknownTotal) {
    return std::format("{}: {} {}", phase.name(),
                       base::diagnostic::FormatCount(done), phase.unit());
  }
  const std::uint64_t shown = std::min(done, total);
  // The percentage fills a column of three digits and its sign.
  return std::format(
      "{}: {:4.0} ({}/{} {})", phase.name(),
      base::quantity::FromHundredths(HundredthsDone(shown, total)),
      base::diagnostic::FormatCount(shown),
      base::diagnostic::FormatCount(total), phase.unit());
}

// The line of a running phase. It adds the throughput and the time left
// when `rate` shows them. A phase that counts no work shows its time so far.
std::string RunningLine(const ProgressPhase& phase, ProgressRate rate) {
  const std::uint64_t done = phase.Done();
  const std::uint64_t total = phase.Total();
  std::string line = Status(phase, done, total);
  const std::chrono::duration<double> elapsed =
      std::chrono::steady_clock::now() - phase.start();
  if (phase.unit().empty()) {
    return line + ", " + base::diagnostic::FormatDuration(elapsed);
  }
  // The work of an earlier run took none of the phase's time.
  const std::uint64_t done_since_start = phase.DoneSinceStart();
  if (rate == ProgressRate::kHidden || done_since_start == 0 ||
      elapsed.count() <= 0.0) {
    return line;
  }
  // The mean rate since the phase began, and the time left at that rate.
  const double per_second =
      static_cast<double>(done_since_start) / elapsed.count();
  line += " | " + base::diagnostic::FormatRate(per_second, phase.unit());
  if (total != ProgressPhase::kUnknownTotal && done < total) {
    const double left = static_cast<double>(total - done) / per_second;
    line += ", ETA " + base::diagnostic::FormatDuration(
                           std::chrono::duration<double>(left));
  }
  return line;
}

// A size of a finished phase: a count with its thousands grouped, or a size
// in bytes.
std::string SizeText(const PhaseSize& size) {
  if (const auto* const bytes = std::get_if<base::quantity::Bytes>(&size.value);
      bytes != nullptr) {
    return std::format("{}", *bytes);
  }
  return base::diagnostic::FormatCount(std::get<std::uint64_t>(size.value));
}

// The "done." line of a finished phase. The phase did all its work, so the
// line shows total/total, or the count when it never knew a total. Then the
// line shows the phase's time and its sizes.
std::string FinishedLine(const ProgressPhase& phase,
                         std::chrono::duration<double> time,
                         std::span<const PhaseSize> sizes) {
  const std::uint64_t all = phase.Work();
  std::string line = std::format("{}, {}", Status(phase, all, all),
                                 base::diagnostic::FormatDuration(time));
  for (const PhaseSize& size : sizes) {
    line += ", " + SizeText(size);
    if (!size.noun.empty()) {
      line += std::format(" {}", size.noun);
    }
  }
  return line + ", done.";
}

// The line of one phase while it is shown. A ShownPhase owns the timer
// thread, which runs from the construction to Stop.
class ShownPhase {
 public:
  // Starts showing `phase`'s line on `output`. On a terminal, `machine`
  // reads the counters of the lines below it, if given. The phase must
  // outlive this object until Stop.
  ShownPhase(const ProgressPhase& phase UMBRA_LIFETIMEBOUND, Output output,
             MachineReader UMBRA_NULLABLE machine)
      : phase_(phase), output_(output), machine_(machine) {
    timer_ = std::jthread([this](const std::stop_token& stop) { Run(stop); });
  }
  ShownPhase(const ShownPhase&) = delete;
  ShownPhase& operator=(const ShownPhase&) = delete;
  ShownPhase(ShownPhase&&) = delete;
  ShownPhase& operator=(ShownPhase&&) = delete;
  ~ShownPhase() = default;

  // Stops the timer thread and waits for it. After Stop, nothing reads the
  // phase.
  void Stop() {
    timer_.request_stop();
    timer_.join();
  }

 private:
  // The timer thread's body. It shows the line until it is stopped.
  void Run(const std::stop_token& stop) {
    // umbra owns this thread, so it sets the state every thread runs with.
    base::thread::ConfigureThread("progress");
    // Nothing notifies this condition variable. Its wait sleeps kInterval,
    // and ends early when the stop token is triggered. Only this thread
    // takes `mutex`. So `mutex` has no order to keep with the locks that
    // Show takes while the thread holds it.
    std::mutex mutex;
    std::condition_variable_any wake;
    std::unique_lock lock(mutex);
    while (!stop.stop_requested()) {
      Show();
      wake.wait_for(lock, stop, kInterval, [] { return false; });
    }
  }

  // Shows the line once. On a terminal it draws the line. Elsewhere it
  // writes the line when the work reaches a further 10%.
  void Show() {
    if (output_ == Output::kTerminal) {
      DrawProgressLine(RunningLine(phase_, phase_.rate()), MachineLines());
      return;
    }
    const std::uint64_t total = phase_.Total();
    if (total == ProgressPhase::kUnknownTotal) {
      return;
    }
    const std::uint64_t tenths =
        HundredthsDone(phase_.Done(), total) / kStepsPerPhase;
    // The 100% line is the "done." line.
    if (tenths > written_tenths_ && tenths < kStepsPerPhase) {
      written_tenths_ = tenths;
      WriteAboveProgressLine(RunningLine(phase_, ProgressRate::kHidden) + "\n");
    }
  }

  // Reads the machine's counters into the window, and returns the lines
  // that show them. There are none without a reader. A render phase shows
  // the render devices' lines too.
  std::vector<std::string> MachineLines() {
    if (machine_ == nullptr) {
      return {};
    }
    const base::machine::MachineSample sample = machine_();
    if (!window_.has_value()) {
      window_.emplace(sample);
    } else {
      window_->Add(sample);
    }
    marks_.BeginRedraw();
    std::vector<std::string> lines;
    for (std::string line : {
             CpuMemoryLine(*window_, marks_),
             GpuLine(*window_, marks_),
             IoLine(*window_, marks_),
         }) {
      if (!line.empty()) {
        lines.push_back("  " + std::move(line));
      }
    }
    if (phase_.name().starts_with(kRenderPhase)) {
      for (const std::string& line : DeviceLines(*window_, marks_)) {
        lines.push_back("  " + line);
      }
    }
    return lines;
  }

  // The phase shown. Its library keeps it alive until it ends it.
  const ProgressPhase& phase_;
  // Where the phase's line goes.
  Output output_;
  // Reads the machine's counters, or null for no machine's lines.
  MachineReader UMBRA_NULLABLE machine_;
  // The machine's samples since the phase began. Only the timer thread
  // touches it.
  std::optional<SampleWindow> window_;
  // Which figures of waiting the machine's lines mark, from one redraw to
  // the next. Only the timer thread touches it.
  FigureMarks marks_;
  // The tenths of the total written off a terminal. Only the timer thread
  // touches it.
  std::uint64_t written_tenths_ = 0;
  // The timer thread. It starts last, once the other members are set.
  std::jthread timer_;
};

// The sink of umbra's phases. It holds the phases shown, each with its timer
// thread, and the notice set last off a terminal.
class StderrProgress final : public base::diagnostic::ProgressSink {
 public:
  // Shows phases on `output` from this call on, with the machine's lines
  // that `machine` reads.
  void SetOutput(Output output, MachineReader UMBRA_NULLABLE machine) {
    output_.store(output, std::memory_order_relaxed);
    machine_.store(machine, std::memory_order_relaxed);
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
        phase, output_.load(std::memory_order_relaxed),
        machine_.load(std::memory_order_relaxed));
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

  void Stopped(const ProgressPhase& phase, PhaseStop why) override {
    End(phase,
        RunningLine(phase, ProgressRate::kHidden) +
            (why == PhaseStop::kCancelled ? ", cancelled." : ", suspended."));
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
    // The notice logs under the cluster component. So
    // UMBRA_LOG=cluster=debug shows it even with -q.
    if (first) {
      UMBRA_LOG_INFO(kCluster, "{}", notice);
    }
  }

 private:
  // Stops showing `phase`, if it is shown, and writes its last line.
  void End(const ProgressPhase& phase, std::string_view line) {
    std::unique_ptr<ShownPhase> shown;
    {
      const std::scoped_lock lock(mutex_);
      if (const auto node = shown_.extract(&phase); !node.empty()) {
        shown = std::move(node.mapped());
      }
    }
    // The join runs outside the lock, so another phase may begin or end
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
  // Reads the machine's counters, from ConfigureProgress. Null for none.
  std::atomic<MachineReader UMBRA_NULLABLE> machine_{nullptr};
  // Guards shown_ and notice_.
  std::mutex mutex_;
  // The phases shown, by address. A phase never moves, and its library ends it
  // before it is destroyed.
  std::map<const ProgressPhase*, std::unique_ptr<ShownPhase>> shown_
      UMBRA_GUARDED_BY(mutex_);
  // The notice set last off a terminal. It is empty when no notice is set.
  std::string notice_ UMBRA_GUARDED_BY(mutex_);
};

// The process's one StderrProgress, made on first use. It outlives every
// phase, as the progress requires of its sink.
StderrProgress& Sink() {
  static StderrProgress sink;
  return sink;
}

}  // namespace

void ConfigureProgress(ProgressDisplay display,
                       MachineReader UMBRA_NULLABLE machine) {
  StderrProgress& sink = Sink();
  if (display == ProgressDisplay::kHidden) {
    sink.SetOutput(Output::kHidden, nullptr);
  } else {
    sink.SetOutput(
        isatty(STDERR_FILENO) == 1 ? Output::kTerminal : Output::kLines,
        machine);
  }
  base::diagnostic::SetProgressSink(&sink);
}

bool IsProgressDrawnInPlace() { return Sink().IsLineDrawn(); }

}  // namespace umbra::diagnostics
