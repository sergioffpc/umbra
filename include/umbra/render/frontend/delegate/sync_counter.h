// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The sync counter is what the prims of the render delegate count and time
// their syncs into. It feeds two things:
//
// - the phase of the frame being synced, which the render's progress shows;
// - the work of each type of prim and of the dicings, which the frame's
//   statistics keep (include/umbra/contract/metric/frame_statistics.h).
//
// The prims live for the whole render, and each frame syncs in a phase of its
// own. So the prims share one counter, and the session points it at each
// frame's phase in turn. include/umbra/render/frontend/delegate/hydra.h says
// when and how the sync runs.
//
// Work, not wall time. Hydra syncs prims in parallel, so counting must be
// safe from any thread. base::diagnostic::ProgressPhase is. The counter sums
// the times in relaxed atomics, because nothing reads them until every prim has
// synced. Each sync costs two reads of the clock. The syncs' times, summed over
// many threads, are time of work. That work exceeds the wall-clock span the
// syncs ran in by up to the number of threads. The counter also keeps the
// dicings' span, from the first one's start to the last one's end. Work about
// equal to that span shows that the dicings ran one at a time.
//
// The CPU time of the dicings. A dicing's own time cannot show whether it ran
// on one thread or on many. A mesh refined on 64 threads in 1 s adds 1 s of
// work, as one refined on one thread does. So each dicing also reads the CPU
// time that the process has used, at its start and at its end. The counter
// keeps the least of the start readings and the most of the end readings.
// Their difference is the CPU time that the process used from the first
// dicing's start to the last one's end. CPU time about equal to the wall time
// shows that the dicing kept one core busy. A refine on n threads uses about
// n times its wall time. The process's other work in that span counts too,
// such as the syncs of other prims.

#pragma once

#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/contract/metric/frame_counts.h"
#include "umbra/contract/metric/frame_statistics.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

// A moment, on the wall clock and on the CPU time that the process has used.
struct DicingInstant {
  // The moment on the monotonic wall clock.
  std::chrono::steady_clock::time_point wall;
  // The CPU time that every thread of the process has used since the process
  // started.
  std::chrono::nanoseconds cpu{};
};

// Reads now on both clocks. The CPU time is 0 when it cannot be read.
[[nodiscard]] DicingInstant DicingNow();

// The count of syncs of one type of prim, and their summed work. Any thread
// may add to it.
class SyncTally {
 public:
  // Adds one sync that took `work`.
  void Add(std::chrono::steady_clock::duration work) noexcept {
    syncs_.fetch_add(1, std::memory_order_relaxed);
    work_.fetch_add(work.count(), std::memory_order_relaxed);
  }

  // Starts again from no sync. Prims must not sync while it runs.
  void Reset() noexcept {
    syncs_.store(0, std::memory_order_relaxed);
    work_.store(0, std::memory_order_relaxed);
  }

  // The syncs and their work since the last Reset. Prims must not sync while
  // it runs.
  [[nodiscard]] contract::metric::PrimSyncStatistics Read() const noexcept {
    return {
        .prims =
            contract::metric::PrimCount(syncs_.load(std::memory_order_relaxed)),
        .work = std::chrono::steady_clock::duration(
            work_.load(std::memory_order_relaxed)),
    };
  }

 private:
  // The syncs added.
  std::atomic<std::uint64_t> syncs_{0};
  // The syncs' summed work, in ticks of the clock.
  std::atomic<std::int64_t> work_{0};
};

// One dicing of a mesh's limit surface, as the counter sums it.
struct Dicing {
  // When the dicing started, before the limit surface's refinement.
  DicingInstant start;
  // When the dicing ended, with its triangles diced.
  DicingInstant end;
  // The triangles of the cage. A face of n corners fans into n − 2.
  contract::metric::TriangleCount cage_triangles;
  // The triangles it diced from the limit surface.
  contract::metric::TriangleCount triangles;
};

// Counts syncs into the phase it is given, and times them, from any thread.
// It counts nothing into a phase before it is given one.
class SyncCounter {
 public:
  // Counts the syncs that follow into `phase`, until another phase is given.
  // It starts their times and dicings from zero. Prims must not sync while it
  // runs.
  void Begin(
      base::diagnostic::ProgressPhase& phase UMBRA_LIFETIME_CAPTURE_BY_THIS);

  // Counts nothing more, until another phase is given.
  void End() { phase_ = nullptr; }

  // Adds one sync to the phase, if one is given. It is safe from any thread
  // while Begin and End do not run.
  void Add() {
    if (phase_ != nullptr) {
      phase_->Add(1);
    }
  }

  // The tally that the syncs of prims of `type` add to. It is safe from any
  // thread, as Add is.
  [[nodiscard]] SyncTally& TallyOf(contract::metric::PrimType type)
      UMBRA_LIFETIMEBOUND {
    return types_.at(static_cast<std::size_t>(type));
  }

  // Adds `dicing`. It is safe from any thread, as Add is.
  void AddDicing(const Dicing& dicing);

  // Gives `sync` the syncs and work of each type of prim since Begin, and the
  // dicings. Prims must not sync while it runs.
  void Read(contract::metric::SyncStatistics& sync) const;

 private:
  // The phase counted into, which the frame being synced owns. It is null
  // between frames.
  base::diagnostic::ProgressPhase* UMBRA_NULLABLE phase_ = nullptr;
  // One tally per PrimType, indexed by its value.
  std::array<SyncTally, contract::metric::kPrimTypes> types_;
  // The dicings counted since Begin.
  std::atomic<std::uint64_t> diced_{0};
  // The dicings' times summed, in ticks of the clock.
  std::atomic<std::int64_t> dicing_work_{0};
  // The triangles of the dicings' cages, before dicing.
  std::atomic<std::uint64_t> cage_triangles_{0};
  // The triangles that the dicings made.
  std::atomic<std::uint64_t> diced_triangles_{0};
  // The earliest start, in ticks since the clock's epoch. It holds the
  // largest value while no dicing is counted.
  std::atomic<std::int64_t> first_start_{0};
  // The latest end, in ticks since the clock's epoch. It holds the smallest
  // value while no dicing is counted.
  std::atomic<std::int64_t> last_end_{0};
  // The least CPU time read at a start, in nanoseconds. It holds the largest
  // value while no dicing is counted.
  std::atomic<std::int64_t> first_cpu_{0};
  // The most CPU time read at an end, in nanoseconds. It holds the smallest
  // value while no dicing is counted.
  std::atomic<std::int64_t> last_cpu_{0};
};

// Times the sync of a prim of one type into a counter, from the timer's
// construction to its end. With no counter it times nothing. A fallback prim
// has no counter, because Hydra creates it outside the stage.
class SyncTimer {
 public:
  // Starts timing a sync of a prim of `type` into `counter`.
  SyncTimer(SyncCounter* UMBRA_NULLABLE counter UMBRA_LIFETIMEBOUND,
            contract::metric::PrimType type)
      : tally_(counter == nullptr ? nullptr : &counter->TallyOf(type)),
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
  // The counter's tally of the prim's type. It is null with no counter.
  SyncTally* UMBRA_NULLABLE tally_;
  // When the sync started.
  std::chrono::steady_clock::time_point start_;
};

// Counts the sync of the prim at `prim_id` into `counter`, and logs it at
// the trace level. A fallback prim has no counter, so nothing is counted.
// Hydra creates fallback prims itself, outside the stage, so they are not
// part of the sync's progress.
inline void CountSync(SyncCounter* UMBRA_NULLABLE counter,
                      const pxr::SdfPath& prim_id) {
  if (counter == nullptr) {
    return;
  }
  counter->Add();
  UMBRA_LOG_TRACE(kUsd, "synced {}", prim_id.GetString());
}

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
