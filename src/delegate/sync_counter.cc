// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the sync counter sums the work of the prims and of the dicings from
// many threads, and hands it to the frame's statistics. Why it sums work
// and not wall time: see src/delegate/sync_counter.h.
//
// 1. Begin zeroes every sum, and sets the dicings' first start to the
//    largest tick and their last end to the smallest, so that the first
//    dicing sets both.
// 2. SyncTally::Add and AddDicing add with relaxed atomics: no sum orders any
//    other memory, and none is read until the prims have synced, which
//    Hydra's own join orders before the read.
// 3. The first start only falls and the last end only rises, each by a
//    compare-and-swap loop.
// 4. DicingNow reads the process's CPU time with
//    clock_gettime(CLOCK_PROCESS_CPUTIME_ID), the sum over its threads.
// 5. Read converts the ticks into seconds.

#include "sync_counter.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <limits>

#include "umbra/core/progress.h"
#include "umbra/delegate/frame_statistics.h"

namespace umbra::delegate::internal {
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

// `ticks` of the clock, in seconds.
PhaseTime SecondsOf(std::int64_t ticks) { return Clock::duration(ticks); }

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

void SyncCounter::Begin(core::ProgressPhase& phase) {
  phase_ = &phase;
  for (SyncTally& tally : kinds_) {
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
  cage_triangles_.fetch_add(dicing.cage_triangles, std::memory_order_relaxed);
  diced_triangles_.fetch_add(dicing.triangles, std::memory_order_relaxed);
  StoreMin(first_start_, dicing.start.wall.time_since_epoch().count());
  StoreMax(last_end_, dicing.end.wall.time_since_epoch().count());
  StoreMin(first_cpu_, dicing.start.cpu.count());
  StoreMax(last_cpu_, dicing.end.cpu.count());
}

void SyncCounter::Read(SyncStatistics& sync) const {
  const auto read = [this](PrimKind kind) {
    return kinds_.at(static_cast<std::size_t>(kind)).Read();
  };
  sync.meshes = read(PrimKind::kMesh);
  sync.materials = read(PrimKind::kMaterial);
  sync.lights = read(PrimKind::kLight);
  sync.cameras = read(PrimKind::kCamera);
  sync.instancers = read(PrimKind::kInstancer);
  sync.settings = read(PrimKind::kSettings);
  sync.unsupported = read(PrimKind::kUnsupported);
  const std::uint64_t diced = diced_.load(std::memory_order_relaxed);
  sync.dicing = {
      .meshes = diced,
      .work = SecondsOf(dicing_work_.load(std::memory_order_relaxed)),
      .wall = diced == 0
                  ? PhaseTime()
                  : SecondsOf(last_end_.load(std::memory_order_relaxed) -
                              first_start_.load(std::memory_order_relaxed)),
      .cpu = diced == 0 ? PhaseTime()
                        : std::chrono::nanoseconds(
                              last_cpu_.load(std::memory_order_relaxed) -
                              first_cpu_.load(std::memory_order_relaxed)),
      .cage_triangles = cage_triangles_.load(std::memory_order_relaxed),
      .triangles = diced_triangles_.load(std::memory_order_relaxed),
  };
}

}  // namespace umbra::delegate::internal
