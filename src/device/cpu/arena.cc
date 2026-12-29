// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device makes its arena, and sets up the threads that enter it.
// src/device/cpu/arena.h says what an arena is, and why a device's threads keep
// to its NUMA node.
//
// How:
//
// 1. oneTBB lists the NUMA nodes that it knows. When the device's node is among
//    them, the arena is bound to it. Otherwise the arena spans every core.
// 2. The observer is made on the arena. oneTBB calls it as each thread enters,
//    and the observer does this:
//    a. It sets up the thread as every thread of umbra
//       (include/umbra/base/thread/thread_setup.h).
//    b. It names the thread, if the thread is one of the pool.
//    c. It charges what Embree allocates on the thread to the device.
//    d. It binds the thread's memory to the node, and keeps the policy that the
//       thread had in a slot of the thread's own.
// 3. oneTBB calls the observer again as the thread leaves. The observer charges
//    Embree's allocations to no device, and gives the thread the kept policy
//    back.

#include "arena.h"

#include <oneapi/tbb/info.h>
#include <oneapi/tbb/task_arena.h>
#include <oneapi/tbb/task_scheduler_observer.h>

#include <algorithm>
#include <atomic>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "embree_memory.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/memory_policy.h"
#include "umbra/base/thread/thread_setup.h"

namespace umbra::device::cpu::internal {
namespace {

// Returns the slot of the calling thread's memory policy from before it
// entered a CPU device's arena. The slot holds a policy only while the
// thread is in the arena.
std::optional<base::machine::MemoryPolicy>& SavedPolicy() {
  thread_local std::optional<base::machine::MemoryPolicy> policy;
  return policy;
}

// Returns the constraints of the arena of NUMA node `node`. They bind the
// arena to the node when oneTBB knows of it, and are automatic otherwise.
// oneTBB names a node by the number that the kernel gives it.
tbb::task_arena::constraints ConstraintsOf(base::identity::NumaNode node) {
  const tbb::numa_node_id number = std::to_underlying(node);
  const std::vector<tbb::numa_node_id> nodes = tbb::info::numa_nodes();
  if (std::ranges::contains(nodes, number)) {
    return tbb::task_arena::constraints(number);
  }
  return {};
}

}  // namespace

ArenaObserver::ArenaObserver(tbb::task_arena& arena,
                             base::identity::NumaNode node,
                             std::string_view name, EmbreeMemory& embree)
    : tbb::task_scheduler_observer(arena),
      node_(node),
      name_(name),
      embree_(&embree) {
  observe(true);
}

ArenaObserver::~ArenaObserver() { observe(false); }

// NOLINTNEXTLINE(custom-umbra-bool-parameter): oneTBB's interface.
void ArenaObserver::on_scheduler_entry(bool is_worker) {
  base::thread::ConfigureThread();
  if (is_worker) {
    base::thread::NameThreadPoolWorker();
  }
  ChargeThreadTo(embree_);
  auto bound = base::machine::BindThreadMemory(node_);
  if (bound.has_value()) {
    SavedPolicy() = *bound;
  } else if (!warned_.exchange(true, std::memory_order_relaxed)) {
    UMBRA_LOG_WARNING(kDevice,
                      "{}: memory not bound to NUMA node {} ({}); it lies "
                      "where the kernel places it",
                      name_, node_, bound.error().message());
  }
}

// NOLINTNEXTLINE(custom-umbra-bool-parameter): oneTBB's interface.
void ArenaObserver::on_scheduler_exit(bool /*is_worker*/) {
  ChargeThreadTo(nullptr);
  std::optional<base::machine::MemoryPolicy>& saved = SavedPolicy();
  if (saved.has_value()) {
    base::machine::RestoreThreadMemory(*saved);
    saved.reset();
  }
}

Arena::Arena(base::identity::NumaNode node, std::string_view name,
             EmbreeMemory& embree)
    : constraints_(ConstraintsOf(node)),
      arena_(constraints_),
      observer_(arena_, node, name, embree) {
  arena_.initialize();
  UMBRA_LOG_DEBUG(kDevice, "{}: arena of {} threads, {}", name,
                  arena_.max_concurrency(),
                  constraints_.numa_id == tbb::task_arena::automatic
                      ? std::string("on no NUMA node")
                      : std::format("on NUMA node {}", constraints_.numa_id));
}

}  // namespace umbra::device::cpu::internal
