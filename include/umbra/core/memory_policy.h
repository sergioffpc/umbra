// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The NUMA memory policy of a thread, where the kernel places the pages the
// thread touches first, and the node a page lies on. A CPU device keeps its
// memory on its node through it
// (docs/adr/0013-devices-render-from-their-own-memory.md).
//
// On a NUMA machine a core reads its own node's memory faster than another
// node's, so a CPU device renders from memory on its node; see
// include/umbra/core/cpu_topology.h. Linux gives a virtual page its physical
// memory when a thread first touches it, not when it is allocated, on the
// node the thread's memory policy chooses: under the default policy, the
// node of the core the thread runs on, if it has memory free. A thread bound
// to a node (MPOL_BIND) takes its pages from that node only, wherever it
// runs, so a device's threads bind themselves to its node while they build
// and render its data, and memory they allocate and touch lies there. A page
// stays where it was placed: binding changes where new pages go, not where
// old ones lie.

#ifndef UMBRA_CORE_MEMORY_POLICY_H_
#define UMBRA_CORE_MEMORY_POLICY_H_

#include <array>
#include <cstdint>
#include <expected>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core {

// A thread's memory policy, as BindThreadMemory saves it.
struct MemoryPolicy {
  // The kernel's MPOL_* mode: MPOL_DEFAULT (0) for the default policy,
  // MPOL_BIND for a bound thread, or whatever policy the thread had.
  int mode = 0;
  // The nodes it names, one bit each (node n is bit n % 64 of word n / 64),
  // as the kernel's mask of unsigned longs lays them out on a 64-bit Linux:
  // nodes 0 to 1023. Unused under MPOL_DEFAULT.
  std::array<std::uint64_t, 16> nodes{};
};

// Binds the memory the calling thread touches first to NUMA node `node`:
// gives its policy before, which RestoreThreadMemory puts back. Fails with
// kInvalidArgument for a node outside 0 to 1023. Fails with
// kUnavailable, naming the kernel's reason, when the kernel refuses: without
// CAP_SYS_NICE, for one, under Docker's default seccomp profile.
[[nodiscard]] std::expected<MemoryPolicy, Error> BindThreadMemory(int node);

// Gives the calling thread back `policy`, which BindThreadMemory saved.
void RestoreThreadMemory(const MemoryPolicy& policy);

// The NUMA node of the page at `address`, which has been touched: an
// untouched page has no physical memory, and so no node yet. A check, for
// the logs, that memory lies where a device meant it to. Fails
// with kUnavailable, naming the kernel's reason, when the kernel cannot
// tell.
[[nodiscard]] std::expected<int, Error> NodeOfPage(const void* address);

}  // namespace umbra::core

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CORE_MEMORY_POLICY_H_
