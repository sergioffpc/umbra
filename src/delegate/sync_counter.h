// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the prims of the render delegate count and time their syncs into:
// the phase of the frame being synced, which the progress of the render
// shows, and the work of each type of prim and of the dicings, which the
// frame's statistics keep (include/umbra/delegate/frame_statistics.h). The
// prims live for the whole render, and each frame syncs in a phase of its
// own; so the prims share one counter, and the session points it at each
// frame's phase in turn. When and how the sync runs is in
// src/delegate/hydra.h.
//
// Work, not wall time. Hydra syncs prims in parallel, so counting must be
// safe from any thread: core::ProgressPhase is, and the times are summed
// in atomics, relaxed, since nothing is read from them until every prim has
// synced. Each sync costs two reads of the clock. The sum of the syncs'
// times on many threads is time of work, which exceeds the span of the wall
// clock they ran in by up to the number of threads; the dicings also keep
// that span, from the first one's start to the last one's end, so that work
// about equal to it shows they ran one at a time.
//
// The CPU time of the dicings. A dicing's own time cannot show whether it
// ran on one thread or on many: a mesh refined on 64 threads in 1 s adds
// 1 s of work, as one refined on one thread does. So each dicing also reads
// the CPU time the process has used, at its start and its end, and the
// counter keeps the least of the first readings and the most of the last:
// the CPU time the process used from the first dicing's start to the last
// one's end. CPU time about equal to the wall time shows the dicing kept
// one core busy; a refine that takes n threads uses about n times its wall
// time. The process's other work in that span, the syncs of other prims,
// counts in it too.

#ifndef UMBRA_DELEGATE_SYNC_COUNTER_H_
#define UMBRA_DELEGATE_SYNC_COUNTER_H_

#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>

#include "umbra/core/log.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/frame_statistics.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// The types of prim whose syncs are timed apart, as SyncStatistics names
// them.
enum class PrimKind : std::uint8_t {
  // A Mesh rprim, its dicing included.
  kMesh,
  // A Material sprim, its network translated.
  kMaterial,
  // One of UsdLux's lights.
  kLight,
  // A Camera sprim.
  kCamera,
  // A point instancer, or USD's native instancing, as Hydra gives it.
  kInstancer,
  // A RenderSettings prim.
  kSettings,
  // An rprim of a type umbra does not take.
  kUnsupported,
};

// The number of PrimKinds.
inline constexpr std::size_t kPrimKinds = 7;

// A moment, on the wall clock and on the CPU time the process has used.
struct DicingInstant {
  // On the monotonic wall clock.
  std::chrono::steady_clock::time_point wall;
  // The CPU time every thread of the process has used, since it started.
  std::chrono::nanoseconds cpu{};
};

// Now, on both clocks; the CPU time 0 when it cannot be read.
[[nodiscard]] DicingInstant DicingNow();

// The syncs of one type of prim and their summed work, added from any
// thread.
class SyncTally {
 public:
  // Adds one sync that took `work`.
  void Add(std::chrono::steady_clock::duration work) noexcept {
    syncs_.fetch_add(1, std::memory_order_relaxed);
    work_.fetch_add(work.count(), std::memory_order_relaxed);
  }

  // Starts again from no sync. Not to be called while prims sync.
  void Reset() noexcept {
    syncs_.store(0, std::memory_order_relaxed);
    work_.store(0, std::memory_order_relaxed);
  }

  // The syncs and their work since the last Reset. Not to be called while
  // prims sync.
  [[nodiscard]] PrimSyncStatistics Read() const noexcept {
    return {
        .prims = syncs_.load(std::memory_order_relaxed),
        .work = std::chrono::steady_clock::duration(
            work_.load(std::memory_order_relaxed)),
    };
  }

 private:
  // The syncs added.
  std::atomic<std::uint64_t> syncs_{0};
  // Their work, in ticks of the clock.
  std::atomic<std::int64_t> work_{0};
};

// One dicing of a mesh's limit surface, as the counter sums it.
struct Dicing {
  // When it started and ended.
  DicingInstant start;
  DicingInstant end;
  // Its cage's triangles, each face fanned, and those it diced.
  std::uint64_t cage_triangles = 0;
  std::uint64_t triangles = 0;
};

// Counts syncs into the phase it is given, and times them, from any thread;
// counts nothing into a phase before it is given one.
class SyncCounter {
 public:
  // Counts the syncs that follow into `phase`, until another is given, and
  // starts their times and dicings from zero. Not to be called while prims
  // sync.
  void Begin(core::ProgressPhase& phase UMBRA_LIFETIME_CAPTURE_BY_THIS);

  // Counts nothing more, until another phase is given.
  void End() { phase_ = nullptr; }

  // Adds `count` syncs to the phase, if one is given; safe from any thread,
  // with Begin and End not running.
  void Add(std::uint64_t count) {
    if (phase_ != nullptr) {
      phase_->Add(count);
    }
  }

  // What the syncs of prims of `kind` are added to, from any thread, as
  // Add.
  [[nodiscard]] SyncTally& TallyOf(PrimKind kind) UMBRA_LIFETIMEBOUND {
    return kinds_.at(static_cast<std::size_t>(kind));
  }

  // Adds `dicing`; safe from any thread, as Add.
  void AddDicing(const Dicing& dicing);

  // Gives `sync` the syncs and work of each type of prim, and the dicings,
  // since Begin. Not to be called while prims sync.
  void Read(SyncStatistics& sync) const;

 private:
  // The phase counted into, owned by the frame being synced; null between
  // frames.
  core::ProgressPhase* UMBRA_NULLABLE phase_ = nullptr;
  // One per PrimKind, by its value.
  std::array<SyncTally, kPrimKinds> kinds_;
  // The dicings: their count, summed work in ticks, triangles before and
  // after, and the earliest start and latest end, in ticks of the clock's
  // epoch, then the least CPU time read at a start and the most at an end,
  // in nanoseconds; each start at the largest value and each end at the
  // smallest while none is counted.
  std::atomic<std::uint64_t> diced_{0};
  std::atomic<std::int64_t> dicing_work_{0};
  std::atomic<std::uint64_t> cage_triangles_{0};
  std::atomic<std::uint64_t> diced_triangles_{0};
  std::atomic<std::int64_t> first_start_{0};
  std::atomic<std::int64_t> last_end_{0};
  std::atomic<std::int64_t> first_cpu_{0};
  std::atomic<std::int64_t> last_cpu_{0};
};

// Times the sync of a prim of one type, from its construction to its end,
// into a counter; times nothing with none, as for a fallback prim, which
// Hydra creates outside the stage.
class SyncTimer {
 public:
  // Starts timing a sync of a prim of `kind` into `counter`.
  SyncTimer(SyncCounter* UMBRA_NULLABLE counter UMBRA_LIFETIMEBOUND,
            PrimKind kind)
      : tally_(counter == nullptr ? nullptr : &counter->TallyOf(kind)),
        start_(counter == nullptr ? std::chrono::steady_clock::time_point()
                                  : std::chrono::steady_clock::now()) {}
  SyncTimer(const SyncTimer&) = delete;
  SyncTimer& operator=(const SyncTimer&) = delete;
  SyncTimer(SyncTimer&&) = delete;
  SyncTimer& operator=(SyncTimer&&) = delete;
  // Adds the sync's time to the counter.
  ~SyncTimer() {
    if (tally_ != nullptr) {
      tally_->Add(std::chrono::steady_clock::now() - start_);
    }
  }

 private:
  // The counter's tally of the prim's type; null with no counter.
  SyncTally* UMBRA_NULLABLE tally_;
  // When the sync started.
  std::chrono::steady_clock::time_point start_;
};

// Counts the sync of the prim at `prim_id` into `counter`, for a prim that is
// not a fallback, which has none, and logs it at the trace level. Hydra
// creates fallback prims itself, outside the stage, so they are not part of
// the sync's progress.
inline void CountSync(SyncCounter* UMBRA_NULLABLE counter,
                      const pxr::SdfPath& prim_id) {
  if (counter == nullptr) {
    return;
  }
  counter->Add(1);
  UMBRA_LOG_TRACE(kUsd, "synced {}", prim_id.GetString());
}

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_SYNC_COUNTER_H_
