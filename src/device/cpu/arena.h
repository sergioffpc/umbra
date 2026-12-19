// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The oneTBB arena of a CPU device is bound to the device's NUMA node. So
// every page its threads first touch lies on the node
// (docs/adr/0001-onetbb-thread-pool.md,
// docs/adr/0013-devices-render-from-their-own-memory.md).
//
// On a NUMA machine, each node's memory is nearer to its own cores than to
// the others'. Linux places a page on the node of the thread that first
// touches it (include/umbra/base/machine/cpu_topology.h). The device runs its
// work only on its node's cores, with their memory policy bound to the node.
// This keeps its render data and film in local memory.
//
// The observer also points each thread's Embree allocations at the device's
// account. So the device counts the bytes Embree holds for it (see
// src/device/cpu/embree_memory.h).

#pragma once

#include <oneapi/tbb/task_arena.h>
#include <oneapi/tbb/task_scheduler_observer.h>

#include <atomic>
#include <string_view>

#include "embree_memory.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/identity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// Configures every thread that enters a CPU device's arena. That covers the
// pool threads and the external thread alike. The observer sets three
// things:
//
// - The thread's floating-point state;
// - The thread's memory policy, bound to the device's NUMA node, so every
//   page first touched in the arena lies on the node;
// - The account the thread's Embree allocations are charged to: the
//   device's.
//
// A thread that leaves the arena gets its own policy back. It then charges
// Embree's allocations to no account. A thread is in one device's arena at
// a time.
class ArenaObserver final : public tbb::task_scheduler_observer {
 public:
  // Observes `arena`, of the device `name` of NUMA node `node`. The
  // arena's Embree allocations go to `embree`.
  ArenaObserver(tbb::task_arena& arena, base::quantity::NumaNode node,
                std::string_view name, EmbreeMemory& embree);
  ArenaObserver(const ArenaObserver&) = delete;
  ArenaObserver& operator=(const ArenaObserver&) = delete;
  ArenaObserver(ArenaObserver&&) = delete;
  ArenaObserver& operator=(ArenaObserver&&) = delete;
  ~ArenaObserver() override;

  // Configures the entering thread as every umbra thread is (see
  // include/umbra/base/thread/thread_setup.h). It binds the thread's memory to
  // the node, and saves the policy the thread had. It charges the thread's
  // Embree allocations to the device. It warns once, as the device, when the
  // policy cannot be bound. The pages then lie where the kernel places them.
  // NOLINTNEXTLINE(umbra-bool-parameter): oneTBB's interface.
  void on_scheduler_entry(bool is_worker) override;

  // Gives the leaving thread back the memory policy it had on entry. It
  // charges the thread's Embree allocations to no account.
  // NOLINTNEXTLINE(umbra-bool-parameter): oneTBB's interface.
  void on_scheduler_exit(bool is_worker) override;

 private:
  // The NUMA node the threads' memory is bound to.
  base::quantity::NumaNode node_;
  // The device's name, for the warning. The device owns it, and outlives
  // the observer.
  std::string_view name_;
  // The device's account of Embree's memory. The device owns it, and
  // outlives the observer.
  EmbreeMemory* embree_;
  // Whether the warning that memory could not be bound was logged. It is
  // logged once per device, not once per thread.
  std::atomic<bool> warned_{false};
};

// The arena of a CPU device. It is bound to the device's NUMA node when
// oneTBB knows of the node. Otherwise it covers every core, as on a machine
// without NUMA.
class Arena {
 public:
  // Makes and initializes the arena of NUMA node `node`, of the device
  // `name`. Its threads charge their Embree allocations to `embree`. `name`
  // and `embree` outlive the arena. It logs its threads and its node, as the
  // device component at debug level.
  Arena(base::quantity::NumaNode node, std::string_view name,
        EmbreeMemory& embree);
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

 private:
  // The arena's constraints: bound to the node when oneTBB knows of it,
  // automatic otherwise.
  tbb::task_arena::constraints constraints_;
  // The arena, initialized as it is made.
  tbb::task_arena arena_;
  // Configures every thread that enters arena_. It is made after arena_, so
  // it is destroyed before arena_.
  ArenaObserver observer_;
};

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
