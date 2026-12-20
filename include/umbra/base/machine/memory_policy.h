// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file sets a thread's NUMA memory policy and finds the node a page
// lies on. The memory policy tells the kernel where to place the pages the
// thread touches first. A CPU device keeps its memory on its node through
// it (docs/adr/0013-devices-render-from-their-own-memory.md).
//
// On a NUMA machine, a core reads its own node's memory faster than another
// node's. So a CPU device renders from memory on its node. NUMA nodes are
// described in include/umbra/base/machine/cpu_topology.h.
//
// Linux gives a virtual page its physical memory when a thread first
// touches the page, not when it is allocated. The thread's memory policy
// chooses the node:
// - The default policy chooses the node of the core the thread runs on, if
//   that node has memory free.
// - A thread bound to a node (MPOL_BIND) takes its pages from that node
//   only, wherever it runs.
// A device's threads bind themselves to the device's node. They stay bound
// while they build and render the device's data. So the memory they
// allocate and touch lies on that node. A page stays where it was placed.
// Binding changes where new pages go, not where old pages lie.

#pragma once

#include <array>
#include <cstdint>
#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::machine {

// Is a memory policy's mode, by the kernel's MPOL_* number. It names a
// mode, and means nothing as a number.
enum class MemoryPolicyMode : int {};

// A thread's memory policy, as BindThreadMemory saves it.
struct MemoryPolicy {
  // The kernel's MPOL_* mode. It is MPOL_DEFAULT (0) for the default policy
  // and MPOL_BIND for a bound thread. Otherwise it is whatever policy the
  // thread had.
  MemoryPolicyMode mode{};
  // The nodes the policy names, one bit each, for nodes 0 to 1023. Node n is
  // bit n % 64 of word n / 64. This is how a 64-bit Linux lays out its mask
  // of unsigned longs. MPOL_DEFAULT leaves it unused.
  std::array<std::uint64_t, 16> nodes{};
};

// Binds the memory the calling thread touches first to NUMA node `node`. It
// returns the thread's earlier policy, which RestoreThreadMemory puts back.
// Fails with kInvalidArgument for a node outside 0 to 1023. Fails with
// kUnavailable when the kernel refuses, and names the kernel's reason.
// Docker's default seccomp profile refuses it without CAP_SYS_NICE, for
// one.
[[nodiscard]] std::expected<MemoryPolicy, core::Error> BindThreadMemory(
    identity::NumaNode node);

// Gives the calling thread back `policy`, which BindThreadMemory saved.
void RestoreThreadMemory(const MemoryPolicy& policy);

// Returns the NUMA node of the page at `address`. The page must have been
// touched: an untouched page has no physical memory, and so no node. The
// logs use it to check that memory lies where a device meant it to. Fails
// with kUnavailable when the kernel cannot tell, and names the kernel's
// reason.
[[nodiscard]] std::expected<identity::NumaNode, core::Error> NodeOfPage(
    const void* address);

}  // namespace umbra::base::machine

UMBRA_ASSUME_NONNULL_END
