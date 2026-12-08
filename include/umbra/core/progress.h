// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The progress of umbra's work, one phase at a time, and the one
// measurement of each phase's time
// (docs/adr/0023-phases-are-timed-and-reported.md). Core reports what
// happens; the app presents it
// (docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md).
//
// A phase is a ProgressPhase: what it does ("Syncing scene"), the unit its
// work counts ("prims") and, once it knows it, the total. Work is added
// from any thread through an atomic counter, which neither allocates nor
// locks. The phase reports to the sink installed (ProgressSink) that it
// began, and how it ended, finished or failed; in between, the sink reads
// the phase's counters at a pace of its own, which is how it sees the
// phase advance, since a report per Add would cost the hot path. A
// finished phase reports the time it took and the few sizes that say how
// much work it was; the time is handed back to the caller too, which keeps
// it in the frame statistics (include/umbra/render/frame_statistics.h).
// What the user sees, the summaries and the report thus show one time per
// phase, measured by two reads of the clock. A phase too short for a user
// to notice (ProgressLine::kNone), and every phase while no sink is
// installed, as for a library used without the app or in a test, reports
// nothing and is timed the same way. A notice (SetProgressNotice), as the
// countdown of a cancel, is reported apart from any phase, for the sink to
// keep in view while it holds.
//
//   core::ProgressPhase phase("Syncing scene", "prims", prims.size());
//   tbb::parallel_for(..., [&](...) { ...; phase.Add(1); });
//   const auto time = phase.Finish({{.value = meshes, .noun = "meshes"}});

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <span>
#include <string>
#include <string_view>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core {

// Whether a phase asks to show its throughput and, with a total, the time
// left, while it runs.
enum class ProgressRate : std::uint8_t {
  // The work done and the total only.
  kHidden,
  // Also the mean rate since the phase began, and the time left at it.
  kShown,
};

// Whether a phase reports, and from when.
enum class ProgressLine : std::uint8_t {
  // It begins as it is constructed.
  kWritten,
  // It reports nothing, whatever the sink, and is only timed: a phase too
  // short for a user to notice.
  kNone,
  // It counts its work and its time from its construction, but begins only
  // once ShowLine is called: a phase that runs beside the one shown, as the
  // render of a product the devices start while the product before still
  // renders, which follows that one.
  kLater,
};

// How a size of a finished phase is meant to be read.
enum class SizeUnit : std::uint8_t {
  // A count of what its noun names ("1,204 prims").
  kCount,
  // Bytes ("31.6 MiB").
  kBytes,
};

// One of the sizes a finished phase reports after its time: how much work
// the phase was.
struct PhaseSize {
  // The count, or the bytes.
  std::uint64_t value = 0;
  // What a count counts, or what the bytes are ("prims", "sent"); bytes may
  // have none. The view lives as long as the call it is passed to.
  std::string_view noun;
  // How the value is read.
  SizeUnit unit = SizeUnit::kCount;
};

class ProgressPhase;

// Where phases and notices report, installed at run time
// (SetProgressSink): the app's presentation, or a test's record. A phase
// calls Began and then Finished or Failed from its owner thread, in that
// order; Began may be missing for a phase of ProgressLine::kLater that
// ended before ShowLine. Between Began and the end, the sink may read the
// phase's counters and fixed fields from any thread; once Finished or
// Failed returns, it must no longer touch the phase, which may be
// destroyed. Its methods are called from the phases' owner threads and the
// notice's, several at once.
class ProgressSink {
 public:
  ProgressSink() = default;
  ProgressSink(const ProgressSink&) = delete;
  ProgressSink& operator=(const ProgressSink&) = delete;
  ProgressSink(ProgressSink&&) = delete;
  ProgressSink& operator=(ProgressSink&&) = delete;
  virtual ~ProgressSink() = default;

  // `phase` began: from its construction, or from ShowLine for one of
  // ProgressLine::kLater, with the work it counted meanwhile.
  virtual void Began(const ProgressPhase& phase) = 0;
  // `phase` finished all its work in `time`, the time it hands its caller,
  // and was that much work: `sizes`, at most two or three, which live as
  // long as the call.
  virtual void Finished(const ProgressPhase& phase,
                        std::chrono::duration<double> time,
                        std::span<const PhaseSize> sizes) = 0;
  // `phase` failed, at the work it had done.
  virtual void Failed(const ProgressPhase& phase) = 0;
  // A notice must stay in view from now on, replacing the one before:
  // `notice`, or none when it is empty.
  virtual void Noticed(std::string_view notice) = 0;
};

// Installs `sink`, or none when null: phases constructed from now on, and
// notices set, report to it. The sink must outlive every phase constructed
// while it is installed. Call it at startup, before a phase begins; any
// thread may.
void SetProgressSink(ProgressSink* UMBRA_NULLABLE sink);

// Reports `notice` to the sink installed, if any: a transient notice that
// must stay in view until another replaces it, or an empty one takes it
// away, as the countdown of a cancel ("Ctrl-C again within 3 s to cancel").
// Callable from any thread.
void SetProgressNotice(std::string_view notice);

// A phase of umbra's work, from its construction to its end. A phase
// destroyed before Finish() fails, so that a phase left on an error
// reports its failure before the caller reports the error. Its owner
// thread, the one that constructs it or the one it is handed to, with a
// happens-before, calls ShowLine, Finish, FinishAt and Fail; any thread
// adds work and reads the counters.
class ProgressPhase {
 public:
  // The total of a phase that does not know it yet.
  static constexpr std::uint64_t kUnknownTotal =
      std::numeric_limits<std::uint64_t>::max();

  // A phase whose total is not known yet, until SetTotal() gives one.
  ProgressPhase(std::string_view name, std::string_view unit,
                ProgressRate rate = ProgressRate::kHidden);
  // A phase of `total` units of work, `name` and `unit` as the user reads
  // them ("Syncing scene", "prims").
  ProgressPhase(std::string_view name, std::string_view unit,
                std::uint64_t total, ProgressRate rate = ProgressRate::kHidden,
                ProgressLine line = ProgressLine::kWritten);
  ProgressPhase(const ProgressPhase&) = delete;
  ProgressPhase& operator=(const ProgressPhase&) = delete;
  ProgressPhase(ProgressPhase&&) = delete;
  ProgressPhase& operator=(ProgressPhase&&) = delete;
  // Fails the phase if it has not ended.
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

  // What the phase does, as constructed; fixed, so any thread may read it.
  [[nodiscard]] std::string_view name() const UMBRA_LIFETIMEBOUND {
    return name_;
  }
  // What its work counts, as constructed; fixed.
  [[nodiscard]] std::string_view unit() const UMBRA_LIFETIMEBOUND {
    return unit_;
  }
  // Whether it asks to show its rate; fixed.
  [[nodiscard]] ProgressRate rate() const { return rate_; }
  // When it began, on the steady clock: its construction; fixed.
  [[nodiscard]] std::chrono::steady_clock::time_point start() const {
    return start_;
  }
  // The work Add counted so far, less what Remove took back; a relaxed
  // read, from any thread.
  [[nodiscard]] std::uint64_t Done() const {
    return done_.load(std::memory_order_relaxed);
  }
  // The total so far, kUnknownTotal while it is not known; a relaxed read,
  // from any thread.
  [[nodiscard]] std::uint64_t Total() const {
    return total_.load(std::memory_order_relaxed);
  }
  // The work a finished phase did: its total once it knows one, else what
  // Add counted.
  [[nodiscard]] std::uint64_t Work() const;

  // Begins a phase of ProgressLine::kLater, with the work counted so far;
  // does nothing for any other phase, once begun, once ended, or without a
  // sink.
  void ShowLine();

  // Ends the phase, finished: all its work is done. Gives the time it took,
  // from the construction to this call, for the caller to keep, and reports
  // it with `sizes`, at most two or three, so that what the user reads
  // still reads at a glance. Once the phase has ended, reports nothing and
  // gives the time it ended with, zero for a failed phase.
  std::chrono::duration<double> Finish(
      std::initializer_list<PhaseSize> sizes = {});

  // Ends the phase as Finish does, its work having ended at `end`, earlier,
  // as the thread that did the last of it read the clock: the time it gives
  // and reports runs from the construction to `end`, not to this call,
  // which may come once the phases before it are reported.
  std::chrono::duration<double> FinishAt(
      std::chrono::steady_clock::time_point end,
      std::initializer_list<PhaseSize> sizes = {});

  // Ends the phase, failed, at the work done so far. Does nothing once the
  // phase has ended.
  void Fail();

 private:
  // Whether the phase has ended; it ends once.
  enum class State : std::uint8_t {
    // Counting, and reported to the sink if it began.
    kRunning,
    // Finished or failed.
    kEnded,
  };

  // Whether the sink was told the phase began; it is told once.
  enum class Reported : std::uint8_t {
    // Not yet: until ShowLine for a phase of ProgressLine::kLater, or ever
    // without a sink.
    kNotYet,
    // Began was reported.
    kBegan,
  };

  // What the phase does, first in what the user reads ("Syncing scene").
  std::string name_;
  // What its work counts ("prims").
  std::string unit_;
  // Whether it asks to show the rate and the time left.
  ProgressRate rate_;
  // The sink it reports to, the one installed at its construction; null
  // when it reports nothing, as a phase of ProgressLine::kNone.
  ProgressSink* UMBRA_NULLABLE sink_;
  // Whether it begins at construction or at ShowLine; fixed.
  ProgressLine line_;
  // Read and written by the phase's owner thread only.
  State state_ = State::kRunning;
  // Whether Began was reported; the owner thread's own.
  Reported reported_ = Reported::kNotYet;
  // When the phase began, for its duration and the sink's rate.
  std::chrono::steady_clock::time_point start_;
  // The time Finish measured; zero until then, and for a failed phase.
  std::chrono::duration<double> elapsed_{};
  // The work done, added from any thread; relaxed, since it orders nothing.
  std::atomic<std::uint64_t> done_{0};
  // The total work, or kUnknownTotal; relaxed, as done_.
  std::atomic<std::uint64_t> total_;
};

}  // namespace umbra::core

UMBRA_ASSUME_NONNULL_END
