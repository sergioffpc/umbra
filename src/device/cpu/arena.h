// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The threads of a CPU device: a group of threads that run on the cores of one
// NUMA node, and whose memory lies on that node.
//
// The problem. A core reads the memory of its own NUMA node faster than that of
// another node (include/umbra/base/machine/cpu_topology.h). So a CPU device
// wants two things: its work done by the cores of its node, and its data in the
// memory of its node. A program gets neither by itself. Linux may run a thread
// on any core. It places a page of memory on the node of the thread that first
// touches it (include/umbra/base/machine/memory_policy.h), so data written by a
// thread elsewhere lies elsewhere.
//
// The arena. umbra shares out its parallel work with oneTBB, a library that
// keeps one pool of threads for the whole process
// (docs/adr/0001-onetbb-thread-pool.md). An arena is a place where some of
// these threads work together on the tasks given to it. An arena can be bound
// to a NUMA node, and the threads in it then run on the node's cores. Each CPU
// device has an arena bound to its node, and does all of its work in it. On a
// machine of two nodes:
//
//        oneTBB's pool of threads
//           │               │
//           ▼               ▼
//    ┌─────────────┐ ┌─────────────┐
//    │ arena, cpu0 │ │ arena, cpu1 │
//    │ on node 0   │ │ on node 1   │
//    └─────────────┘ └─────────────┘
//
// The observer. A thread of the pool may work in one arena now, and in another
// after that. So it is set up each time it enters an arena. oneTBB calls an
// observer whenever a thread enters or leaves. The observer of a CPU device
// binds the memory of the entering thread to the device's node. All that the
// thread touches first then lies on the node: the copies of the prims, the
// BVHs, the film. As the thread leaves, it gets back the binding that it had.
//
// The observer also notes that whatever Embree allocates on this thread is for
// this device. So the device can count the bytes that Embree holds for it
// (src/device/cpu/embree_memory.h).

#pragma once

#include <oneapi/tbb/task_arena.h>
#include <oneapi/tbb/task_scheduler_observer.h>

#include <atomic>
#include <string_view>

#include "embree_memory.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// Sets up every thread that enters a CPU device's arena, be it a thread of the
// pool or the one that gives the arena its work. The observer sets:
// - the thread's floating-point mode, and the stack for its crash report
//   (include/umbra/base/thread/thread_setup.h);
// - the thread's memory policy, which binds the pages that it touches first to
//   the device's NUMA node;
// - the device that Embree's allocations on the thread are charged to.
//
// As a thread leaves, it gets its own memory policy back, and Embree's
// allocations are charged to no device. A thread is in the arena of one device
// at a time.
class ArenaObserver final : public tbb::task_scheduler_observer {
 public:
  // Observes `arena`, of the device `name` of NUMA node `node`. The
  // arena's Embree allocations go to `embree`.
  ArenaObserver(tbb::task_arena& arena, base::identity::NumaNode node,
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
  // NOLINTNEXTLINE(custom-umbra-bool-parameter): oneTBB's interface.
  void on_scheduler_entry(bool is_worker) override;

  // Gives the leaving thread back the memory policy it had on entry. It
  // charges the thread's Embree allocations to no account.
  // NOLINTNEXTLINE(custom-umbra-bool-parameter): oneTBB's interface.
  void on_scheduler_exit(bool is_worker) override;

 private:
  // The NUMA node the threads' memory is bound to.
  base::identity::NumaNode node_;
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
  Arena(base::identity::NumaNode node, std::string_view name,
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
