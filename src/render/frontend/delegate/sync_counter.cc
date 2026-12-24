// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the counter adds up work from many threads.
// include/umbra/render/frontend/delegate/sync_counter.h explains work, wall
// time and CPU time.
//
// 1. Begin sets every sum to zero. It sets the first start of the dicings to
//    the largest time there is, and their last end to the smallest. So the
//    first dicing replaces both.
// 2. Add and AddDicing add with relaxed atomics. Such an addition loses
//    nothing, but says nothing about the order of other memory. None is needed:
//    Hydra waits for its threads to finish, and only then does anything read
//    the sums.
// 3. The first start may only become smaller, and the last end only larger. A
//    thread reads the value, compares, and writes its own only if no other
//    thread has changed the value meanwhile. Otherwise it tries again. This is
//    a compare-and-swap loop.
// 4. DicingNow reads the CPU time of the process with
//    clock_gettime(CLOCK_PROCESS_CPUTIME_ID).
// 5. Read gives the statistics the sums. The times of the dicings become
//    seconds.

#include "umbra/render/frontend/delegate/sync_counter.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <limits>

#include "umbra/base/diagnostic/progress.h"
#include "umbra/contract/metric/frame_counts.h"
#include "umbra/contract/metric/frame_statistics.h"

namespace umbra::render::frontend::delegate {
namespace {

using Clock = std::chrono::steady_clock;

// Lowers `least` to `value` when `value` is smaller.
void StoreMin(std::atomic<std::int64_t>& least, std::int64_t value) {
  std::int64_t current = least.load(std::memory_order_relaxed);
  while (value < current && !least.compare_exchange_weak(
                                current, value, std::memory_order_relaxed)) {
  }
}

// Raises `most` to `value` when `value` is larger.
void StoreMax(std::atomic<std::int64_t>& most, std::int64_t value) {
  std::int64_t current = most.load(std::memory_order_relaxed);
  while (value > current && !most.compare_exchange_weak(
                                current, value, std::memory_order_relaxed)) {
  }
}

// Converts `ticks` of the clock into seconds.
contract::metric::PhaseTime SecondsOf(std::int64_t ticks) {
  return Clock::duration(ticks);
}

}  // namespace

DicingInstant DicingNow() {
  timespec cpu{};
  // NOLINTNEXTLINE(misc-include-cleaner): <ctime> declares it, from POSIX.
  const bool read = clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu) == 0;
  return {
      .wall = Clock::now(),
      .cpu = read ? std::chrono::seconds(cpu.tv_sec) +
                        std::chrono::nanoseconds(cpu.tv_nsec)
                  : std::chrono::nanoseconds(0),
  };
}

void SyncCounter::Begin(base::diagnostic::ProgressPhase& phase) {
  phase_ = &phase;
  for (SyncTally& tally : types_) {
    tally.Reset();
  }
  diced_.store(0, std::memory_order_relaxed);
  dicing_work_.store(0, std::memory_order_relaxed);
  cage_triangles_.store(0, std::memory_order_relaxed);
  diced_triangles_.store(0, std::memory_order_relaxed);
  first_start_.store(std::numeric_limits<std::int64_t>::max(),
                     std::memory_order_relaxed);
  last_end_.store(std::numeric_limits<std::int64_t>::min(),
                  std::memory_order_relaxed);
  first_cpu_.store(std::numeric_limits<std::int64_t>::max(),
                   std::memory_order_relaxed);
  last_cpu_.store(std::numeric_limits<std::int64_t>::min(),
                  std::memory_order_relaxed);
}

void SyncCounter::AddDicing(const Dicing& dicing) {
  diced_.fetch_add(1, std::memory_order_relaxed);
  dicing_work_.fetch_add((dicing.end.wall - dicing.start.wall).count(),
                         std::memory_order_relaxed);
  cage_triangles_.fetch_add(dicing.cage_triangles.Value(),
                            std::memory_order_relaxed);
  diced_triangles_.fetch_add(dicing.triangles.Value(),
                             std::memory_order_relaxed);
  StoreMin(first_start_, dicing.start.wall.time_since_epoch().count());
  StoreMax(last_end_, dicing.end.wall.time_since_epoch().count());
  StoreMin(first_cpu_, dicing.start.cpu.count());
  StoreMax(last_cpu_, dicing.end.cpu.count());
}

void SyncCounter::Read(contract::metric::SyncStatistics& sync) const {
  for (std::size_t type = 0; type < contract::metric::kPrimTypes; ++type) {
    sync.prim_types.at(type) = types_.at(type).Read();
  }
  const std::uint64_t diced = diced_.load(std::memory_order_relaxed);
  sync.dicing = {
      .meshes = contract::metric::DicedMeshCount(diced),
      .work = SecondsOf(dicing_work_.load(std::memory_order_relaxed)),
      .wall = diced == 0
                  ? contract::metric::PhaseTime()
                  : SecondsOf(last_end_.load(std::memory_order_relaxed) -
                              first_start_.load(std::memory_order_relaxed)),
      .cpu = diced == 0 ? contract::metric::PhaseTime()
                        : std::chrono::nanoseconds(
                              last_cpu_.load(std::memory_order_relaxed) -
                              first_cpu_.load(std::memory_order_relaxed)),
      .cage_triangles = contract::metric::TriangleCount(
          cage_triangles_.load(std::memory_order_relaxed)),
      .triangles = contract::metric::TriangleCount(
          diced_triangles_.load(std::memory_order_relaxed)),
  };
}

}  // namespace umbra::render::frontend::delegate
