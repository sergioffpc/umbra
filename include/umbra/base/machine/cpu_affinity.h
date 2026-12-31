// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Keeps every thread of the process on the logical CPUs of some NUMA nodes.
// This file owns what a thread's affinity is.
//
// The problem. `umbra denoise --devices=cpu0` denoises on the cores of NUMA
// node 0 alone (include/umbra/base/machine/cpu_topology.h explains the nodes).
// The denoiser, Open Image Denoise, starts its work on threads of oneTBB's
// pool, in an arena of its own (docs/adr/0001-onetbb-thread-pool.md). umbra
// cannot bind that arena to a node, as a CPU device binds its own
// (src/device/cpu/arena.h).
//
// Affinity. Linux keeps, for each thread, the set of logical CPUs that the
// thread may run on: its affinity. A thread starts with the affinity of the
// thread that creates it. So once every thread of the process has the CPUs of
// the nodes as its affinity, every thread that the process starts later has
// them too, those of oneTBB's pool among them:
//
//   before   main thread: any CPU      pool threads: any CPU
//   RunEveryThreadOn(the CPUs of node 0, from CpusOfNodes in cpu_topology.h)
//   after    main thread: node 0       pool threads: node 0, new ones too
//
// A thread's memory is not bound: Linux gives a thread its new pages from the
// node of the core that it runs on, when that node has memory free
// (include/umbra/base/machine/memory_policy.h).
//
// The container that umbra runs in may allow fewer CPUs: Linux then keeps the
// CPUs of the affinity that it allows, and leaves the others out.

#pragma once

#include <expected>
#include <span>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/machine/cpu_topology.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::machine {

// Sets the affinity of every thread of the process to `cpus`, logical CPUs as
// sysfs numbers them, less those that the process's container does not allow.
// The threads that the process starts later run on them too. Returns how many
// CPUs the calling thread runs on then. Fails with kInvalidArgument when
// `cpus` holds no CPU, and with kUnavailable when Linux refuses the affinity
// of a thread, as for CPUs that the container allows none of, or when the
// threads cannot be listed.
[[nodiscard]] std::expected<CpuCount, core::Error> RunEveryThreadOn(
    std::span<const int> cpus);

}  // namespace umbra::base::machine

UMBRA_ASSUME_NONNULL_END
