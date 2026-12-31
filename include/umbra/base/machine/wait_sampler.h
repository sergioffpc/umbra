// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Measures how long umbra's threads wait on files that a server outside the
// kernel serves. This file owns what the wait sampler is
// (docs/adr/0076-waits-on-fuse-mounts-are-sampled-from-system-calls.md).
//
// The problem. A thread that reads a file of a FUSE or virtiofs mount sleeps
// until a server answers. The kernel's own measure of IO waits misses most of
// that time (include/umbra/base/machine/thread_wait.h says why). So no counter
// holds it, and umbra has to find it out by looking.
//
// Sampling. One more thread of umbra, the sampler's own, looks at all the
// others at regular intervals. Each look is a sample. At one instant, Linux can
// say whether a thread is asleep in a read, and of which file. If the sampler
// finds a thread waiting, it takes it that the wait lasts until the next look,
// and counts one interval. Here a look comes every 10 ms, and each column is
// 2 ms:
//
//   the thread waits      ░░░░░░░░░░░░░     ░░░
//   the sampler looks  │    │    │    │    │    │
//   it counts, in ms   0   10   10   10    0    0
//
// The thread waited 26 ms and then 6 ms, 32 ms in all, and the sampler counts
// 30. It counted a little too much for the first wait, and missed the second.
// One sample may be wrong by up to one interval. Over many samples, the errors
// in both directions even out, and the count comes close to the time waited.
//
// A time of the clock. A sample counts one interval for a resource, however
// many threads wait on it. So the result is the time during which at least one
// thread waited. That is what the kernel's measure gives too, the `some` total
// of pressure stall information (include/umbra/base/machine/io_wait.h). So the
// two can be compared.
//
// When it samples. Looking costs a little, so the sampler's thread runs only
// while something needs the figure. Whoever needs it opens a span, and closes
// it at the end:
//
//   what opens the span                 a sample every
//   an IO meter that measures a phase   10 ms
//   the devices, while they render      100 ms
//
// The phases are loading the stage, writing a product and writing a checkpoint.
// The devices need one because a CPU device reads its texture tiles from their
// files while it renders
// (docs/adr/0013-devices-render-from-their-own-memory.md). With spans of both
// kinds open, the sampler looks every 10 ms. With none open, its thread does
// not exist. All this is the same whether or not a terminal shows the progress.
//
// The cost. A sample reads one small file for each thread, and three more for a
// thread asleep in a file system call. The sampler does so on its own thread,
// off the render's hot path (docs/adr/0003-no-allocations-on-the-hot-path.md),
// and takes no lock that a device's thread takes. A span opens and closes where
// a phase is timed, never on a device's thread while it renders.
//
//   const WaitSampler::Span sampling(ProcessWaitSampler(),
//                                    SamplingPace::kPhase);
//   ... the phase ...
//   const std::optional<SampledWaits> waits = ProcessWaitSampler().Read();

#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "umbra/base/core/safety.h"
#include "umbra/base/machine/thread_wait.h"
#include "umbra/base/quantity/index.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::machine {

// The time a sampler caught a thread waiting on a FUSE mount, by the
// resource the wait counts toward, since the sampler was made. Each grows
// by one sampling interval at most a sample.
struct SampledWaits {
  // The time waited on the disk: on a virtiofs mount.
  std::chrono::microseconds disk{0};
  // The time waited on the network: on a FUSE network mount.
  std::chrono::microseconds network{0};
};

// Is the tag of the threads a sample catches waiting.
struct WaitingThread {
  using Rep = std::uint32_t;
};

// How many threads a sample caught waiting.
using WaitingThreadCount = quantity::Count<WaitingThread>;

// The threads that one sample caught waiting, by the resource each wait
// counts toward.
struct WaitingThreads {
  // The threads asleep in a file system call on a virtiofs mount.
  WaitingThreadCount disk;
  // The threads asleep in a file system call on a FUSE network mount.
  WaitingThreadCount network;
};

// How often a span has the sampler sample.
enum class SamplingPace : std::uint8_t {
  // Every kPhaseInterval: a phase that an IO meter measures.
  kPhase,
  // Every kRenderInterval: the devices' render.
  kRender,
};

// Is the tag of the spans open on a sampler.
struct SamplingSpan {
  using Rep = std::uint64_t;
};

// How many spans are open on a sampler.
using SpanCount = quantity::Count<SamplingSpan>;

// Is the tag of the spans opened and closed on a sampler, since it was
// made: each opening or closing is one change of its pace.
struct PaceChange {
  using Rep = std::uint64_t;
};

// How many times a sampler's pace changed.
using PaceChangeCount = quantity::Count<PaceChange>;

// The time between two samples at each pace. A phase lasts seconds, and
// its hint needs its blocked share within a few percent. A render lasts
// minutes, and the live progress shows shares of the last second.
inline constexpr std::chrono::milliseconds kPhaseInterval{10};
inline constexpr std::chrono::milliseconds kRenderInterval{100};

// Returns the time between two samples while `phases` spans of kPhase and
// `renders` spans of kRender are open: the shortest interval among them.
// It returns none when no span is open.
[[nodiscard]] std::optional<std::chrono::milliseconds> SamplingInterval(
    SpanCount phases, SpanCount renders);

// Returns the file descriptor that thread `tid` waits on now, by the
// thread's files under `process_directory`, a process's directory of /proc.
// It is the descriptor of the file system call the thread sleeps in
// (WaitedDescriptor). It returns none for a thread that waits on no file,
// or whose files cannot be read.
[[nodiscard]] std::optional<int> ReadWaitedDescriptor(
    const std::string& process_directory, ThreadId tid);

// Samples the threads of one process while a span is open. The file's
// description says what a sample counts.
class WaitSampler {
 public:
  // A sampler of the process whose directory of /proc is
  // `process_directory`: "/proc/self" for umbra's own. It checks once
  // whether the system call of a thread of the process can be read. No
  // thread runs until a span opens.
  explicit WaitSampler(std::string process_directory);
  WaitSampler(const WaitSampler&) = delete;
  WaitSampler& operator=(const WaitSampler&) = delete;
  WaitSampler(WaitSampler&&) = delete;
  WaitSampler& operator=(WaitSampler&&) = delete;
  // Stops the sampler's thread, if a span is still open. The process's
  // sampler goes at the process's exit, which may come while a render runs.
  ~WaitSampler();

  // A time during which the sampler samples. The sampler must outlive it.
  class Span {
   public:
    // Has `sampler` sample at `pace` from now on. The first span to open
    // starts the sampler's thread.
    Span(WaitSampler& sampler UMBRA_LIFETIMEBOUND, SamplingPace pace);
    Span(const Span&) = delete;
    Span& operator=(const Span&) = delete;
    Span(Span&&) = delete;
    Span& operator=(Span&&) = delete;
    // Ends the span. The last span to close stops the sampler's thread,
    // and waits for it.
    ~Span();

   private:
    // The sampler that samples over the span.
    WaitSampler& sampler_;
    // The span's pace.
    SamplingPace pace_;
  };

  // Returns the time caught so far. It returns none without a source: when
  // no thread's system call can be read, as on a kernel that hides it.
  // With a source and no wait caught, both times are 0.
  [[nodiscard]] std::optional<SampledWaits> Read() const UMBRA_EXCLUDES(mutex_);

 private:
  // The pace at one instant.
  struct Pace {
    // The time to the next sample. None when no span is open.
    std::optional<std::chrono::milliseconds> interval;
    // The spans opened and closed so far.
    PaceChangeCount changes;
  };

  // Counts one more span of `pace`, and starts the thread if none runs.
  void Open(SamplingPace pace) UMBRA_EXCLUDES(lifecycle_, mutex_);
  // Counts one span of `pace` fewer. Without a span left, it waits for the
  // thread to end.
  void Close(SamplingPace pace) UMBRA_EXCLUDES(lifecycle_, mutex_);
  // The thread's body: it samples at the pace of the open spans, until
  // none is open.
  void Run() UMBRA_EXCLUDES(mutex_);
  // Returns the pace now.
  [[nodiscard]] Pace PaceNow() const UMBRA_EXCLUDES(mutex_);
  // Adds `time` to the time of each resource that `waiting` holds a thread
  // on.
  void Count(const WaitingThreads& waiting, std::chrono::microseconds time)
      UMBRA_EXCLUDES(mutex_);
  // Sleeps until `wake`. It returns sooner when a span opens or closes
  // after the pace's changes numbered `changes`.
  void SleepUntil(std::chrono::steady_clock::time_point wake,
                  PaceChangeCount changes) UMBRA_EXCLUDES(mutex_);

  // The process's directory of /proc.
  std::string process_directory_;
  // Held while a span opens or closes, so that the thread starts and ends
  // once at a time. The thread never takes it. A span that opens or closes
  // counts itself under mutex_ while it holds this lock, so this lock comes
  // first.
  std::mutex lifecycle_ UMBRA_ACQUIRED_BEFORE(mutex_);
  // Guards what follows.
  mutable std::mutex mutex_;
  // The open spans of kPhase.
  SpanCount phases_ UMBRA_GUARDED_BY(mutex_);
  // The open spans of kRender.
  SpanCount renders_ UMBRA_GUARDED_BY(mutex_);
  // The spans opened and closed so far. A change ends the thread's sleep.
  PaceChangeCount changes_ UMBRA_GUARDED_BY(mutex_);
  // The time caught so far. None without a source.
  std::optional<SampledWaits> waits_ UMBRA_GUARDED_BY(mutex_);
  // Signalled when a span opens or closes. It waits on mutex_ itself.
  std::condition_variable_any changed_;
  // The sampler's thread. It runs while a span is open. It is the last
  // member, so it ends before the rest goes.
  std::jthread thread_ UMBRA_GUARDED_BY(lifecycle_);
};

// Returns the sampler of umbra's own process. The IO meters, the devices'
// render and the live progress share it.
[[nodiscard]] WaitSampler& ProcessWaitSampler();

}  // namespace umbra::base::machine

UMBRA_ASSUME_NONNULL_END
