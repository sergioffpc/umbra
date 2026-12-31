// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Chooses the NUMA node on which a thread's memory lies, and tells on which
// node a piece of memory lies. This file owns what first touch is.
//
// The problem. The memory of a large machine is split among NUMA nodes, and a
// core reads its own node's memory faster than another node's
// (include/umbra/base/machine/cpu_topology.h). So a CPU device wants all the
// data it renders from on its own node
// (docs/adr/0013-devices-render-from-their-own-memory.md). But `new` and
// `malloc` have no parameter for a node.
//
// First touch. Linux handles memory in pages, blocks of one fixed size, such as
// 4 KiB. When a program allocates memory, it gets a range of addresses, and
// there is no memory behind the new ones yet. The first time a thread reads or
// writes an address of a page, the kernel stops the thread for a moment, finds
// a free page in the memory chips, and puts it behind that address. That first
// access is the first touch. So the node of a page is decided when the page is
// first touched, and by the thread that touches it. The thread that allocated
// it has no say:
//
//   1. A thread on node 0 allocates 4 pages:   -   -   -   -
//   2. A thread on node 1 writes the first 2:  1   1   -   -
//   3. A thread on node 0 writes the others:   1   1   0   0
//
// The number is the node that a page lies on, and `-` is a page with no memory
// behind it.
//
// Memory policy. Which node the kernel takes the page from depends on the
// memory policy of the thread that touches it:
//
// - The default policy takes it from the node of the core that the thread runs
//   on, if that node has memory free. Otherwise it takes it from another node,
//   and says nothing.
// - A thread bound to a node (the policy MPOL_BIND) takes its pages from that
//   node alone, wherever the thread runs.
//
// What a device does. Each thread that works for a CPU device binds itself to
// the device's node when it joins the device, and gets its earlier policy back
// when it leaves (src/device/cpu/arena.h). In between, it builds the device's
// data and renders from it. So the pages that the device touches first lie on
// its node.
//
// What binding does not do. A page stays where it was placed. Binding a thread
// decides where its new pages go, and moves none of the old ones. An allocator
// may also hand out memory that was freed before, whose pages are already
// placed.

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
