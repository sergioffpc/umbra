// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The oneTBB arena of a CPU device, and the observer that configures its
// threads. See src/device/cpu/arena.h for why a device's threads keep to
// its NUMA node.
//
// How:
//
// 1. The arena's constraints bind it to the node when oneTBB lists the node
//    among those it knows. Otherwise the arena spans every core.
// 2. The observer, made on the arena, sees every thread enter it.
//    a. It sets the thread's floating-point state.
//    b. It names a oneTBB pool thread the first time the thread enters
//       (include/umbra/base/thread/thread_setup.h).
//    c. It charges the thread's Embree allocations to the device.
//    d. It binds the thread's memory policy to the node. It keeps the policy
//       the thread had in a thread-local slot.
// 3. As the thread leaves the arena, the observer restores that policy. It
//    charges the thread's Embree allocations to no device. So a thread that
//    serves another device next binds and charges afresh.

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
#include "umbra/base/machine/memory_policy.h"
#include "umbra/base/quantity/identity.h"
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
tbb::task_arena::constraints ConstraintsOf(base::quantity::NumaNode node) {
  const tbb::numa_node_id number = std::to_underlying(node);
  const std::vector<tbb::numa_node_id> nodes = tbb::info::numa_nodes();
  if (std::ranges::contains(nodes, number)) {
    return tbb::task_arena::constraints(number);
  }
  return {};
}

}  // namespace

ArenaObserver::ArenaObserver(tbb::task_arena& arena,
                             base::quantity::NumaNode node,
                             std::string_view name, EmbreeMemory& embree)
    : tbb::task_scheduler_observer(arena),
      node_(node),
      name_(name),
      embree_(&embree) {
  observe(true);
}

ArenaObserver::~ArenaObserver() { observe(false); }

// NOLINTNEXTLINE(umbra-bool-parameter): oneTBB's interface.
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

// NOLINTNEXTLINE(umbra-bool-parameter): oneTBB's interface.
void ArenaObserver::on_scheduler_exit(bool /*is_worker*/) {
  ChargeThreadTo(nullptr);
  std::optional<base::machine::MemoryPolicy>& saved = SavedPolicy();
  if (saved.has_value()) {
    base::machine::RestoreThreadMemory(*saved);
    saved.reset();
  }
}

Arena::Arena(base::quantity::NumaNode node, std::string_view name,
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
