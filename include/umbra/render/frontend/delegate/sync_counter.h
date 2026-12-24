// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the prims count and time their syncs into. It feeds the progress that
// umbra shows, as in "Syncing scene", and the figures that the frame's
// statistics keep of each type of prim
// (include/umbra/contract/metric/frame_statistics.h).
//
// The prims live for the whole render, and each frame syncs in a phase of its
// own. So the prims share one counter, and the session points it at each
// frame's phase in turn. include/umbra/render/frontend/delegate/hydra.h says
// when the sync runs.
//
// Work and wall time. Hydra syncs the meshes in parallel. So there are two
// times, and they differ. The wall time is what a clock on the wall shows from
// the start to the end. The work is the time of every sync, added up:
//
//   thread A   ▐███ mesh 1 ███▌▐███ mesh 2 ███▌     4 s + 4 s
//   thread B   ▐███████ mesh 3 ███████████████▌     8 s
//              └───────── wall time: 8 s ─────┘     work: 16 s
//
// The counter sums the work of each type of prim. For the dicings, which cut
// smooth surfaces into triangles
// (include/umbra/render/frontend/subdivision/dicing.h), it also keeps the wall
// time, from the first one's start to the last one's end. Work equal to the
// wall time shows that they ran one at a time.
//
// CPU time. One question is still open. A mesh that is refined on 64 threads in
// 1 s adds 1 s of work, and so does a mesh refined on one thread in 1 s. So
// each dicing also reads the CPU time: the time that all the threads of the
// process have been running, added up. It reads it at its start and at its end.
// The counter keeps the smallest start and the largest end, and their
// difference is what the process used meanwhile. On 64 threads that is about 64
// s for each second of wall time, and on one thread about 1 s. Whatever else
// the process does in that time counts too, such as the syncs of other prims.
//
// Threads. Any thread may add to the counter. The sums are atomics, with the
// relaxed order, which is enough because nothing reads them until every prim
// has synced. A sync costs two readings of the clock.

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
