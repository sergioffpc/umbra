// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The progress of umbra's work, one phase at a time, and the one
// measurement of each phase's time
// (docs/adr/0023-phases-are-timed-and-reported.md). Core reports what
// happens, and the app presents it
// (docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md).
//
// Phases. A phase is a ProgressPhase. It names what it does ("Syncing
// scene") and the unit its work counts ("prims"). It holds the total once
// it knows the total. Any thread adds work through an atomic counter, which
// neither allocates nor locks.
//
// Reports. A phase reports to the installed sink (ProgressSink):
//
// - when it begins;
// - when it ends: finished, failed, or stopped before its work was done
//   (PhaseStop).
//
// In between, the sink reads the phase's counters at its own pace. That is
// how the sink sees the phase advance. A report on every Add would cost
// the hot path too much.
//
// One time. A finished phase reports the time it took, and a few sizes
// that say how much work it was. The phase also returns that time to its
// caller, which keeps it in the frame statistics
// (include/umbra/contract/metric/frame_statistics.h). So the user's view, the
// summaries and the report all show one time per phase. Two reads of the
// clock measure it.
//
// Silent phases. Some phases report nothing, yet are timed the same way:
//
// - a phase too short for a user to notice (ProgressLine::kNone);
// - every phase while no sink is installed, as for a library used without
//   the app, or in a test.
//
// Notices. A notice (SetProgressNotice) is reported apart from any phase.
// The countdown of a cancel is one. The sink keeps the notice in view until
// another replaces it.
//
//   ProgressPhase phase("Syncing scene", "prims", prims.size());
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
#include <variant>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::diagnostic {

// Whether a phase asks the sink to show its rate while it runs. With a
// total, the sink can also show the time left.
enum class ProgressRate : std::uint8_t {
  // The sink shows the work done and the total only.
  kHidden,
  // The sink also shows the mean rate since the phase began. It shows the
  // time left at that rate.
  kShown,
};

// Whether a phase reports, and from when.
enum class ProgressLine : std::uint8_t {
  // The phase begins as it is constructed.
  kWritten,
  // The phase reports nothing, whatever the sink, and is only timed. It
  // suits a phase too short for a user to notice.
  kNone,
  // The phase counts its work and its time from its construction. It
  // begins only once ShowLine is called. It suits a phase that runs beside
  // the one shown. One example is the render of a product that the devices
  // start while the product before still renders. Its line follows that
  // product's.
  kLater,
};

// Why a phase stopped before its work was done, without failing. The user
// asked it to stop.
enum class PhaseStop : std::uint8_t {
  // The run is suspended, and resumes later from its checkpoint.
  kSuspended,
  // The run is cancelled.
  kCancelled,
};

// One size a finished phase reports after its time. The sizes say how much
// work the phase was.
struct PhaseSize {
  // A count of what the size's noun names ("1,204 prims"), or a size in
  // bytes ("31.6 MiB").
  std::variant<std::uint64_t, quantity::Bytes> value;
  // What a count counts, or what the bytes are ("prims", "sent"). Bytes
  // may have no noun. The view lives as long as the call that takes it.
  std::string_view noun;
};

class ProgressPhase;

// Where phases and notices report. The sink is installed at run time
// (SetProgressSink). It is the app's presentation, or a test's record.
//
// The contract of a phase with its sink:
//
// - The phase's owner thread calls Began, then Finished, Failed or Stopped,
//   in that order.
// - Began is missing for a phase of ProgressLine::kLater that ended before
//   ShowLine.
// - Between Began and the end, the sink may read the phase's counters and
//   fixed fields from any thread.
// - Once Finished, Failed or Stopped returns, the sink no longer touches the
//   phase.
//   The phase may then be destroyed.
//
// The phases' owner threads and the notices' threads call the methods,
// several at once.
class ProgressSink {
 public:
  ProgressSink() = default;
  ProgressSink(const ProgressSink&) = delete;
  ProgressSink& operator=(const ProgressSink&) = delete;
  ProgressSink(ProgressSink&&) = delete;
  ProgressSink& operator=(ProgressSink&&) = delete;
  virtual ~ProgressSink() = default;

  // Says that `phase` began. A phase begins at its construction. A phase
  // of ProgressLine::kLater begins at ShowLine, with the work it counted
  // meanwhile.
  virtual void Began(const ProgressPhase& phase) = 0;
  // Says that `phase` finished all its work in `time`. That is the time the
  // phase returns to its caller. `sizes` says how much work it was: two or
  // three sizes at most, which live as long as the call.
  virtual void Finished(const ProgressPhase& phase,
                        std::chrono::duration<double> time,
                        std::span<const PhaseSize> sizes) = 0;
  // Says that `phase` failed, at the work it had done.
  virtual void Failed(const ProgressPhase& phase) = 0;
  // Says that `phase` stopped for `why`, at the work it had done. It did not
  // fail.
  virtual void Stopped(const ProgressPhase& phase, PhaseStop why) = 0;
  // Says that `notice` stays in view from now on, in place of the one
  // before. An empty `notice` takes the notice away.
  virtual void Noticed(std::string_view notice) = 0;
};

// Installs `sink`, or no sink when `sink` is null. Phases constructed from
// now on, and notices set, report to it. The sink outlives every phase
// constructed while it is installed. Call this at startup, before a phase
// begins. Any thread may call it.
void SetProgressSink(ProgressSink* UMBRA_NULLABLE sink);

// Reports `notice` to the installed sink, if there is one. A notice is a
// transient message, such as the countdown of a cancel ("Ctrl-C again
// within 3 s to cancel"). It stays in view until another notice replaces
// it. An empty notice takes it away. Any thread may call this.
void SetProgressNotice(std::string_view notice);

// A phase of umbra's work, from its construction to its end.
//
// A phase destroyed before Finish() fails. So a phase left on an error
// reports its failure before the caller reports the error.
//
// The owner thread calls ShowLine, Finish, FinishAt, Fail and Stop. The owner
// is the thread that constructs the phase, or a thread it is handed to with a
// happens-before. Any thread adds work and reads the counters.
class ProgressPhase {
 public:
  // The total of a phase that does not know its total yet.
  static constexpr std::uint64_t kUnknownTotal =
      std::numeric_limits<std::uint64_t>::max();

  // A phase whose total is unknown until SetTotal() gives one.
  ProgressPhase(std::string_view name, std::string_view unit,
                ProgressRate rate = ProgressRate::kHidden);
  // A phase of `total` units of work. The user reads `name` and `unit` as
  // given ("Syncing scene", "prims").
  ProgressPhase(std::string_view name, std::string_view unit,
                std::uint64_t total, ProgressRate rate = ProgressRate::kHidden,
                ProgressLine line = ProgressLine::kWritten);
  ProgressPhase(const ProgressPhase&) = delete;
  ProgressPhase& operator=(const ProgressPhase&) = delete;
  ProgressPhase(ProgressPhase&&) = delete;
  ProgressPhase& operator=(ProgressPhase&&) = delete;
  // Fails the phase if it has not ended.
  ~ProgressPhase();

  // Sets the total, once it is known or when it grows. Any thread may call
  // this.
  void SetTotal(std::uint64_t total) [[clang::nonblocking]] {
    total_.store(total, std::memory_order_relaxed);
  }

  // Adds `count` to the work done. Any thread may call this, on the hot
  // path too: it neither allocates nor locks.
  void Add(std::uint64_t count) [[clang::nonblocking]] {
    done_.fetch_add(count, std::memory_order_relaxed);
  }

  // Takes `count` back off the work done, for work that runs again.
  // `count` is at most what Add counted. Any thread may call this. It
  // neither allocates nor locks.
  void Remove(std::uint64_t count) [[clang::nonblocking]] {
    done_.fetch_sub(count, std::memory_order_relaxed);
  }

  // What the phase does, as constructed. It is fixed, so any thread may
  // read it.
  [[nodiscard]] std::string_view name() const UMBRA_LIFETIMEBOUND {
    return name_;
  }
  // What the phase's work counts, as constructed. Fixed.
  [[nodiscard]] std::string_view unit() const UMBRA_LIFETIMEBOUND {
    return unit_;
  }
  // Whether the phase asks to show its rate. Fixed.
  [[nodiscard]] ProgressRate rate() const { return rate_; }
  // When the phase was constructed, on the steady clock. Fixed.
  [[nodiscard]] std::chrono::steady_clock::time_point start() const {
    return start_;
  }
  // The work Add counted so far, less what Remove took back. Any thread may
  // read it, relaxed.
  [[nodiscard]] std::uint64_t Done() const {
    return done_.load(std::memory_order_relaxed);
  }
  // The total so far, or kUnknownTotal while the total is unknown. Any
  // thread may read it, relaxed.
  [[nodiscard]] std::uint64_t Total() const {
    return total_.load(std::memory_order_relaxed);
  }
  // The work a finished phase did. That is its total when it knows one,
  // and otherwise what Add counted.
  [[nodiscard]] std::uint64_t Work() const;

  // Begins a phase of ProgressLine::kLater, with the work counted so far.
  // It does nothing for any other phase. It also does nothing once the
  // phase has begun or ended, or when the phase has no sink.
  void ShowLine();

  // Ends the phase as finished: all its work is done. Returns the time from
  // the construction to this call, for the caller to keep. Reports that
  // time with `sizes` to the sink. Two or three sizes at most keep the
  // user's line readable at a glance.
  //
  // Once the phase has ended, Finish reports nothing. It returns the time
  // the phase ended with, which is zero for a failed phase.
  std::chrono::duration<double> Finish(
      std::initializer_list<PhaseSize> sizes = {});

  // Ends the phase as Finish does, but the work ended earlier, at `end`.
  // The thread that did the last of the work read `end` from the clock.
  // The time runs from the construction to `end`, not to this call. This
  // call may come later, once the phases before it are reported.
  std::chrono::duration<double> FinishAt(
      std::chrono::steady_clock::time_point end,
      std::initializer_list<PhaseSize> sizes = {});

  // Ends the phase as failed, at the work done so far. Does nothing once
  // the phase has ended.
  void Fail();

  // Ends the phase as stopped for `why`, at the work done so far. The phase
  // has not failed: the user asked it to stop. Does nothing once the phase
  // has ended.
  void Stop(PhaseStop why);

 private:
  // Whether the phase has ended. A phase ends once.
  enum class State : std::uint8_t {
    // The phase counts its work. The sink sees it, if it began.
    kRunning,
    // Finished, failed or stopped.
    kEnded,
  };

  // Whether the sink was told that the phase began. The sink is told once.
  enum class Reported : std::uint8_t {
    // Not told. A phase of ProgressLine::kLater stays here until ShowLine.
    // A phase without a sink stays here always.
    kNotYet,
    // The sink received Began.
    kBegan,
  };

  // What the phase does ("Syncing scene"). The user reads it first.
  std::string name_;
  // What the phase's work counts ("prims").
  std::string unit_;
  // Whether the phase asks to show the rate and the time left.
  ProgressRate rate_;
  // The sink the phase reports to: the one installed at its construction.
  // Null when the phase reports nothing, as with ProgressLine::kNone.
  ProgressSink* UMBRA_NULLABLE sink_;
  // Whether the phase begins at construction or at ShowLine. Fixed.
  ProgressLine line_;
  // Whether the phase has ended. Only the owner thread reads and writes it.
  State state_ = State::kRunning;
  // Whether Began was reported. Only the owner thread touches it.
  Reported reported_ = Reported::kNotYet;
  // When the phase was constructed. The duration and the sink's rate run
  // from here.
  std::chrono::steady_clock::time_point start_;
  // The time Finish measured. Zero until then, and for a failed or stopped
  // phase.
  std::chrono::duration<double> elapsed_{};
  // The work done, added from any thread. Relaxed, since it orders nothing.
  std::atomic<std::uint64_t> done_{0};
  // The total work, or kUnknownTotal. Relaxed, as done_ is.
  std::atomic<std::uint64_t> total_;
};

}  // namespace umbra::base::diagnostic

UMBRA_ASSUME_NONNULL_END
