// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The progress of umbra's work on stderr, one line per phase
// (docs/adr/0002-cli-diagnostics-on-stderr.md), and the one measurement of
// each phase's time (docs/adr/0023-phases-are-timed-and-reported.md):
//
//   Loading stage: 100% (3/3 layers), 412 ms, 1,204 prims, done.
//   Syncing scene:  42% (2,100,000/5,000,000 prims) | 1.2 Mprims/s, ETA 2.40 s
//   Rendering a.exr:  12% (8/64 passes) | Ctrl-C again within 3 s to cancel
//
// A phase is a ProgressPhase: it shows its name, the work done and, once it
// knows it, the total, in its unit. Work is added from any thread through an
// atomic counter, which neither allocates nor locks; a timer thread of the
// phase formats and writes the line. On a terminal the line is redrawn in
// place, at most every 100 ms; otherwise a line is written at every 10%. A
// phase ends with its "done." or "failed." line; the "done." line adds the
// phase's time and the few sizes that say how much work it was, and the
// time is handed back to the caller, which keeps it in the frame
// statistics (include/umbra/render/frame_statistics.h). The line, the
// summaries and the report thus show one time per phase, measured by two
// reads of the clock. A phase that writes no line (the merge of the films)
// is timed the same way. A suffix (SetProgressSuffix) may end the line drawn
// in place for a while, whatever phase draws it: a notice that must stay in
// view, as the countdown of a cancel.
//
//   core::ProgressPhase phase("Syncing scene", "prims", prims.size());
//   tbb::parallel_for(..., [&](...) { ...; phase.Add(1); });
//   const auto time = phase.Finish({{.value = meshes, .noun = "meshes"}});

#ifndef UMBRA_CORE_PROGRESS_H_
#define UMBRA_CORE_PROGRESS_H_

#include <atomic>
#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core {

// Whether progress is shown: -q hides it.
enum class ProgressDisplay : std::uint8_t {
  // No progress line, and no timer thread per phase.
  kHidden,
  // Shown in place on a terminal, at every 10% otherwise.
  kShown,
};

// Whether a phase's line shows its throughput and, with a total, the time
// left, while it runs on a terminal.
enum class ProgressRate : std::uint8_t {
  // The line shows the work done and the total only.
  kHidden,
  // The line adds "| 1.2 Mprims/s, ETA 2.4 s", from the mean rate since the
  // phase began.
  kShown,
};

// Whether a phase writes a line, and from when.
enum class ProgressLine : std::uint8_t {
  // It writes its line from its construction, unless progress is hidden.
  kWritten,
  // It writes none, whatever the progress, and is only timed: a phase too
  // short for a user to notice.
  kNone,
  // It counts its work and its time from its construction, but writes its
  // line only once ShowLine is called: a phase that runs beside the one
  // whose line is shown, as the render of a product the devices start
  // while the product before still renders, whose line follows that one's.
  kLater,
};

// How a size on a phase's "done." line is written.
enum class SizeUnit : std::uint8_t {
  // A count, followed by its noun: "1,204 prims" (FormatCount).
  kCount,
  // Bytes, in binary units: "31.6 MiB" (FormatBytes).
  kBytes,
};

// One of the sizes a phase's "done." line shows after its time: how much
// work the phase was.
struct PhaseSize {
  // The count, or the bytes.
  std::uint64_t value = 0;
  // What a count counts, or what the bytes are, as written after the value
  // ("prims", "sent"); bytes may have none.
  std::string_view noun;
  // How the value is written.
  SizeUnit unit = SizeUnit::kCount;
};

// Configures the process's progress: hidden, or shown in place when stderr
// is a terminal and at every 10% otherwise. Call it once, at startup, before
// a phase begins. Progress is hidden until it is called.
void ConfigureProgress(ProgressDisplay display);

// Whether phases draw their line in place, on a terminal, as
// ConfigureProgress found: the only line a suffix (SetProgressSuffix) shows
// on.
bool IsProgressLineDrawn();

// Ends the progress line drawn in place with " | " and `suffix`, whichever
// phase draws it, from now until another suffix replaces it or an empty
// one takes it away: a transient notice that log lines cannot scroll away,
// as a countdown ("| Ctrl-C again within 3 s to cancel"). Redraws the line
// shown at once. The line is cut to the terminal's width before the
// suffix is. Shows nothing where the line is not drawn in place
// (IsProgressLineDrawn). Callable from any thread.
void SetProgressSuffix(std::string_view suffix);

// A phase of umbra's work, shown from its construction to its end. One
// phase shows its line at a time: a phase that runs beside it waits to show
// its own (ProgressLine::kLater). A phase destroyed before Finish() fails, so
// that a phase left on an error ends with "failed." before the caller reports
// the error. Its owner thread, the one that constructs it or the one it is
// handed to, with a happens-before, calls ShowLine, Finish, FinishAt and
// Fail; any thread adds work.
class ProgressPhase {
 public:
  // The total of a phase that does not know it yet.
  static constexpr std::uint64_t kUnknownTotal =
      std::numeric_limits<std::uint64_t>::max();

  // A phase whose total is not known yet: it shows its count only, until
  // SetTotal() gives one.
  ProgressPhase(std::string_view name, std::string_view unit,
                ProgressRate rate = ProgressRate::kHidden);
  // A phase of `total` units of work, `name` and `unit` as they show in its
  // line ("Syncing scene", "prims").
  ProgressPhase(std::string_view name, std::string_view unit,
                std::uint64_t total, ProgressRate rate = ProgressRate::kHidden,
                ProgressLine line = ProgressLine::kWritten);
  ProgressPhase(const ProgressPhase&) = delete;
  ProgressPhase& operator=(const ProgressPhase&) = delete;
  ProgressPhase(ProgressPhase&&) = delete;
  ProgressPhase& operator=(ProgressPhase&&) = delete;
  // Fails the phase if it has not ended, then stops its timer thread.
  ~ProgressPhase();

  // Sets the total, once it is known or when it grows. Callable from any
  // thread.
  void SetTotal(std::uint64_t total) [[clang::nonblocking]] {
    total_.store(total, std::memory_order_relaxed);
  }

  // Adds `count` to the work done. Callable from any thread, on the hot
  // path: it neither allocates nor locks.
  void Add(std::uint64_t count) [[clang::nonblocking]] {
    done_.fetch_add(count, std::memory_order_relaxed);
  }

  // Takes `count`, at most what Add counted, back off the work done: work
  // that is to be done again. Callable from any thread: it neither
  // allocates nor locks.
  void Remove(std::uint64_t count) [[clang::nonblocking]] {
    done_.fetch_sub(count, std::memory_order_relaxed);
  }

  // The work a finished phase shows done: its total once it knows one,
  // else what Add counted.
  [[nodiscard]] std::uint64_t Work() const;

  // Starts showing the line of a phase of ProgressLine::kLater, with the
  // work counted so far; does nothing for any other phase, once shown, once
  // ended, or when progress is hidden.
  void ShowLine();

  // Ends the phase with its "done." line: all its work is done, so the line
  // shows the total, whatever Add counted, the time the phase took, then
  // `sizes`, at most two or three, so that the line still reads at a
  // glance. Gives that time, from the construction to this call, for the
  // caller to keep; once the phase has ended, writes nothing and gives the
  // time it ended with, zero for a failed phase.
  std::chrono::duration<double> Finish(
      std::initializer_list<PhaseSize> sizes = {});

  // Ends the phase as Finish does, its work having ended at `end`, earlier,
  // as the thread that did the last of it read the clock: the time it gives
  // and shows runs from the construction to `end`, not to this call, which
  // may come once the lines before the phase's are written.
  std::chrono::duration<double> FinishAt(
      std::chrono::steady_clock::time_point end,
      std::initializer_list<PhaseSize> sizes = {});

  // Ends the phase with its "failed." line, at the work done so far. Does
  // nothing once the phase has ended.
  void Fail();

 private:
  friend void ConfigureProgress(ProgressDisplay display);
  friend bool IsProgressLineDrawn();

  // Where phases are shown.
  enum class Output : std::uint8_t {
    // Nowhere: progress is hidden.
    kHidden,
    // On a terminal: one line, redrawn in place.
    kTerminal,
    // On a file or pipe: a line at every 10%.
    kLines,
  };

  // Whether the phase has written its last line; it ends once.
  enum class State : std::uint8_t {
    // Shown, and its timer thread runs.
    kRunning,
    // Finished or failed.
    kEnded,
  };

  // Where phases are shown, from ConfigureProgress().
  static std::atomic<Output>& ConfiguredOutput();

  // The timer thread: shows the line until the phase ends.
  void Run(const std::stop_token& stop);
  // Shows the line once: draws it on a terminal, or writes it when the work
  // reaches a further 10% otherwise.
  void Show();
  // Stops the timer thread and writes the last line.
  void End(std::string_view line);
  // "<Phase>:  75% (9/12 <unit>)", or "<Phase>: 9 <unit>" without a total.
  [[nodiscard]] std::string Status(std::uint64_t done,
                                   std::uint64_t total) const;
  // The line of the running phase, with the throughput and the time left
  // when the phase shows them.
  [[nodiscard]] std::string RunningLine(ProgressRate rate) const;

  // What the phase does, first in its line ("Syncing scene").
  std::string name_;
  // What its work counts ("prims"), after the counts and in the rate.
  std::string unit_;
  // Whether its running line shows the rate and the time left.
  ProgressRate rate_;
  // Where it is shown, fixed at construction from ConfiguredOutput().
  Output output_;
  // Whether its line waits for ShowLine; fixed at construction.
  ProgressLine line_;
  // Read and written by the phase's owner thread only.
  State state_ = State::kRunning;
  // When the phase began, for its rate, time left and duration.
  std::chrono::steady_clock::time_point start_;
  // The time Finish measured; zero until then, and for a failed phase.
  std::chrono::duration<double> elapsed_{};
  // The work done, added from any thread; relaxed, since it orders nothing.
  std::atomic<std::uint64_t> done_{0};
  // The total work, or kUnknownTotal; relaxed, as done_.
  std::atomic<std::uint64_t> total_;
  // The tenths of the total written off a terminal; the timer thread's own.
  std::uint64_t written_tenths_ = 0;
  // Started at the end of the constructor, once the rest is initialized,
  // or by ShowLine for a phase of ProgressLine::kLater.
  std::jthread timer_;
};

}  // namespace umbra::core

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CORE_PROGRESS_H_
