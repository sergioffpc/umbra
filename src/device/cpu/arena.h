// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The oneTBB arena of a CPU device, bound to its NUMA node, so that every
// page its threads first touch lies on the node
// (docs/adr/0001-onetbb-thread-pool.md,
// docs/adr/0013-devices-render-from-their-own-memory.md).
//
// On a NUMA machine each node's memory is nearer to its own cores than to
// the others', and Linux places a page on the node of the thread that first
// touches it; see include/umbra/core/cpu_topology.h. Running a device's
// work only on its node's cores, with their memory policy bound to the
// node, keeps its render data and film in local memory. The observer also
// points each thread's Embree allocations at the device's account, so that
// the device counts the bytes Embree holds for it (see
// src/device/cpu/embree_memory.h).

#ifndef UMBRA_DEVICE_CPU_ARENA_H_
#define UMBRA_DEVICE_CPU_ARENA_H_

#include <oneapi/tbb/task_arena.h>
#include <oneapi/tbb/task_scheduler_observer.h>

#include <atomic>
#include <string_view>

#include "embree_memory.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// Configures every thread that enters a CPU device's arena, its pool threads
// and the external thread alike: its floating-point state, and its memory
// policy, bound to the device's NUMA node, so that every page first touched
// in the arena lies on the node, and the account its Embree allocations are
// charged to, the device's. A thread leaving the arena gets its own policy
// back, and charges Embree's allocations to no account. A thread is in one
// device's arena at a time.
class ArenaObserver final : public tbb::task_scheduler_observer {
 public:
  // Observes `arena`, of the device `name` of NUMA node `node`, whose
  // Embree allocations go to `embree`.
  ArenaObserver(tbb::task_arena& arena, int node, std::string_view name,
                EmbreeMemory& embree);
  ArenaObserver(const ArenaObserver&) = delete;
  ArenaObserver& operator=(const ArenaObserver&) = delete;
  ArenaObserver(ArenaObserver&&) = delete;
  ArenaObserver& operator=(ArenaObserver&&) = delete;
  ~ArenaObserver() override;

  // Configures the entering thread as every umbra thread is (see
  // include/umbra/core/thread_setup.h), its memory bound to the node,
  // saving the policy it had, and its Embree allocations charged to the
  // device. Warns once, as the device, when the policy
  // cannot be bound; the pages then lie where the kernel places them.
  // NOLINTNEXTLINE(umbra-bool-parameter): oneTBB's interface.
  void on_scheduler_entry(bool is_worker) override;

  // Gives the leaving thread back the memory policy it had on entry, and
  // charges its Embree allocations to no account.
  // NOLINTNEXTLINE(umbra-bool-parameter): oneTBB's interface.
  void on_scheduler_exit(bool is_worker) override;

 private:
  // The NUMA node the threads' memory is bound to.
  int node_;
  // The device's name, for the warning; owned by the device, which outlives
  // the observer.
  std::string_view name_;
  // The device's account of Embree's memory; owned by the device, which
  // outlives the observer.
  EmbreeMemory* embree_;
  // Whether the warning that memory could not be bound was logged: once per
  // device, not once per thread.
  std::atomic<bool> warned_{false};
};

// The arena of a CPU device: bound to its NUMA node when oneTBB knows of
// it, and over every core otherwise, as on a machine without NUMA.
class Arena {
 public:
  // The arena of NUMA node `node`, of the device `name`, initialized, whose
  // threads charge their Embree allocations to `embree`; both outlive it.
  // Logs, as the device component at debug level, its threads and its node.
  Arena(int node, std::string_view name, EmbreeMemory& embree);
  Arena(const Arena&) = delete;
  Arena& operator=(const Arena&) = delete;
  Arena(Arena&&) = delete;
  Arena& operator=(Arena&&) = delete;
  ~Arena() = default;

  // Runs `work` in the arena, on the calling thread and the arena's
  // pool threads, and waits for it.
  template <typename Work>
  void Execute(const Work& work) {
    arena_.execute(work);
  }

  // The threads it runs work on at once: the cores of its node, or of the
  // machine; fixed once it is made, and cheap.
  [[nodiscard]] int concurrency() const;

 private:
  // Bound to the node when oneTBB knows of it, automatic otherwise.
  tbb::task_arena::constraints constraints_;
  // The arena, initialized as it is made.
  tbb::task_arena arena_;
  // Configures every thread that enters arena_; made after it, so destroyed
  // before it.
  ArenaObserver observer_;
};

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_CPU_ARENA_H_
