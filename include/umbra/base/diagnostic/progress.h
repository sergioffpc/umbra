// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The progress of umbra's work, one phase at a time. This file owns what a
// phase is, and how umbra measures its time.
//
// The problem. A render may take hours. While it runs, its user wants to see
// that it advances, and how much is left. When it ends, they want to know where
// the time went. Only the code that does the work can say either. But many
// threads share that work, and some of them run the hot path: the code that a
// device repeats for every sample of every pixel. A thread there may not stop
// to write a line (include/umbra/base/core/single_source.h).
//
// Phases. A phase is one part of umbra's work that umbra times and reports,
// such as loading the scene's files, or rendering one image
// (docs/adr/0023-phases-are-timed-and-reported.md). The code that does the work
// makes a ProgressPhase as it starts. The phase holds:
//
// - its name: what it does, such as "Syncing scene";
// - its unit: what its work counts, such as "prims", the objects of a scene.
//   A phase with no unit counts no work, and shows only its time, such as a
//   compile that umbra waits for;
// - its total: how many units there are, once that is known;
// - a counter of the units done so far.
//
// Counting. A thread that has done some work adds it to the counter, and goes
// on. The counter is atomic: several threads may add at once, no work is lost,
// and no thread waits for a lock. Adding allocates nothing, writes nothing and
// calls nobody.
//
// Earlier work. A phase may start with some of its work done by an earlier run,
// as when a render goes on from a checkpoint. That work counts in the counter,
// since it is not left to do. But the phase spent no time on it. So the phase
// also remembers how much of the counter it is, and the rate leaves it out. For
// example, a phase starts with 90 of 100 units done, and does 1 more in 60 s.
// It shows 91%. Its rate is 1 unit per 60 s, so the 9 units left take 9 min.
//
// Reporting. The phase speaks to a sink (ProgressSink), an object that shows
// the progress to somebody. It calls the sink at most twice: as it begins, and
// as it ends. In between, the sink reads the counter whenever it likes. For
// example, the umbra command reads it every 100 ms and redraws a line on the
// terminal (apps/umbra/progress_output.h):
//
//   threads     +1  +3  +1  +2  +1  +1  +4  +2  +1
//             ┬────────┬────────┬────────┬────────┬──▶ time
//   sink    Began    reads    reads    reads   Finished
//             └────── the time of the phase ──────┘
//
// So the cost of showing the progress depends on how often the sink reads, and
// not on how fast the threads work.
//
// The end. A phase ends once, in one of three ways:
//
// - it finished: all its work is done;
// - it failed: an error stopped it. A phase destroyed before its end also
//   fails, so code that returns early on an error reports the failure;
// - it stopped: the user asked for it (PhaseStop).
//
// One time. The phase reads the clock as it is made and as it finishes. The
// difference is its time. The phase reports that time to the sink, with a few
// sizes that say how much work it was. It also returns the same time to its
// caller, which keeps it in the frame statistics
// (include/umbra/contract/metric/frame_statistics.h). Nobody measures the phase
// a second time. So the user's view, the summaries and the report of the run
// all show the same time.
//
// Phases that report nothing. A phase is timed even when nobody shows it. That
// is the case of:
//
// - a phase too short for a user to notice (ProgressLine::kNone);
// - every phase while no sink is installed, as when a library is used without
//   the umbra command, or in a test. The program installs the sink, for the
//   reasons in
//   docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md.
//
// Notices. A notice is a short message that belongs to no phase, and has to
// stay in view while it holds. An example is the countdown "Ctrl-C again within
// 3 s to cancel". The sink shows it until another notice replaces it
// (SetProgressNotice).
//
// Here is a phase in code, from its start to its end:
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
  // The sink also shows the mean rate: the work the phase itself did
  // (DoneSinceStart), divided by the time since the phase was constructed. It
  // shows the time left at that rate.
  kShown,
};

// Whether a phase reports, and from when.
enum class ProgressLine : std::uint8_t {
  // The phase begins as it is constructed.
  kWritten,
  // The phase reports nothing, whatever the sink, and is only timed. It
  // suits a phase too short for a user to notice.
  kNone,
  // The phase counts its work and its time from its construction, but
  // reports that it began only once ShowLine is called. It suits a phase
  // that runs beside the one shown. For example, the devices start to render
  // an image while the image before it still renders. The line of the second
  // image shows only after the line of the first.
  kLater,
};

// Why a phase stopped before its work was done, without failing. The user
// asked it to stop.
enum class PhaseStop : std::uint8_t {
  // The run is suspended: it can go on later from its checkpoint
  // (include/umbra/coordinator/checkpoint/checkpoint.h).
  kSuspended,
  // The run is cancelled: what the phase did is given up.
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

// Receives what phases and notices report, and shows it to somebody. The
// program installs its sink with SetProgressSink. The sink of the umbra
// command draws lines, and the sink of a test keeps the events.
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
//   phase. The phase may then be destroyed.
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
// One thread at a time owns the phase: the thread that constructs it, or a
// thread that it is handed to with a happens-before. Only the owner thread
// calls AddEarlier, ShowLine, Finish, FinishAt, Fail and Stop. Any thread adds
// work with Add and reads the counters.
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

  // Adds `count` to the work done, as work that an earlier run did. The rate
  // leaves it out. The owner thread calls this before the phase begins for the
  // sink, so the sink never takes that work for the phase's own. A phase that
  // reports therefore has to be of ProgressLine::kLater, before ShowLine.
  void AddEarlier(std::uint64_t count);

  // Takes `count` back off the work done, for work that runs again.
  // `count` is at most what Add counted, so an earlier run's work stays. Any
  // thread may call this. It neither allocates nor locks.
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
  // The work done so far: what Add and AddEarlier counted, less what Remove
  // took back. Any thread may read it, relaxed.
  [[nodiscard]] std::uint64_t Done() const {
    return done_.load(std::memory_order_relaxed);
  }
  // The work the phase itself did so far: Done(), without the work of an
  // earlier run. The rate comes from it. Any thread may read it, relaxed.
  [[nodiscard]] std::uint64_t DoneSinceStart() const {
    return Done() - earlier_.load(std::memory_order_relaxed);
  }
  // The total so far, or kUnknownTotal while the total is unknown. Any
  // thread may read it, relaxed.
  [[nodiscard]] std::uint64_t Total() const {
    return total_.load(std::memory_order_relaxed);
  }
  // The work a finished phase did. That is its total when it knows one,
  // and otherwise Done().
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
  // the phase ended with, which is zero for a failed or stopped phase.
  std::chrono::duration<double> Finish(
      std::initializer_list<PhaseSize> sizes = {});

  // Ends the phase as Finish does, for work that ended earlier, at `end`.
  // The time runs from the construction to `end`, not to this call. It suits
  // a phase that waits for the phases before it to be reported. The thread
  // that did the last of the work reads `end` from the clock, and the owner
  // thread calls FinishAt once the phase's turn comes.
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
  // The part of done_ that an earlier run did. It is fixed once the phase
  // begins for the sink. Relaxed, as done_ is.
  std::atomic<std::uint64_t> earlier_{0};
  // The total work, or kUnknownTotal. Relaxed, as done_ is.
  std::atomic<std::uint64_t> total_;
};

}  // namespace umbra::base::diagnostic

UMBRA_ASSUME_NONNULL_END
