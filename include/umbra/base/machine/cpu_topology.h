// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file reads the CPUs of the machine from Linux's sysfs. It gives one
// entry per NUMA node with CPUs. Each entry holds the model, the cores and
// threads, the memory attached to the node, and the caches. The entry groups
// the cores by their cache sizes. A render device on the CPU is one NUMA node
// (docs/adr/0004-render-devices.md). `umbra devices` shows what this file
// reads.
//
// A NUMA (non-uniform memory access) machine splits its memory among nodes.
// A node is a group of cores with the memory controllers and DRAM attached
// to it. A node is a socket, or part of one when the firmware divides a
// socket into several nodes. Every core can read every node's memory. A read
// from the core's own node is local. A read from another node crosses the
// interconnect between the nodes. That read takes longer. It also shares the
// interconnect's bandwidth with every other remote read. The kernel gives
// the relative cost of each pair of nodes as a distance. The distance is 10
// for a node's own memory, and more for every other node's. Between sockets
// it is about twice as much.
//
// Memory latency bounds ray tracing more than arithmetic does. A ray walks
// down a bounding volume hierarchy, tests triangles and shades from texels.
// These reads are scattered, and no prefetcher predicts them. Each is a
// cache miss that waits on DRAM. Suppose a renderer left its render data on
// one node. Every core of the other nodes would then pay the remote latency
// on most of its misses. So umbra makes each node a device of its own:
// - the device's threads run on the node's cores;
// - the device holds its own copy of the render data, allocated and first
//   touched on the node;
// - while the device renders, it reads only that copy
//   (docs/adr/0013-devices-render-from-their-own-memory.md).
// The kernel places each page: see include/umbra/base/machine/memory_policy.h.
//
// The cores of one node differ too. A core runs one or more hardware
// threads, which share its caches. This is simultaneous multithreading
// (SMT). A group of cores shares a last-level cache: a die, or a core
// complex. A hybrid CPU mixes cores whose caches differ. The caches and the
// widest vector ISA of the cores tell how fast a node renders. So this file
// reads them, and the device shows them.

#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::machine {

// Is the tag of a node's physical cores, not counting their hardware
// threads.
struct Core {
  using Rep = std::uint32_t;
};

// Is the tag of the logical CPUs a kernel schedules on: the hardware
// threads of the cores, 2 per core with SMT on.
struct Cpu {
  using Rep = std::uint64_t;
};

// Is the tag of the instances of one cache level: the slices of a shared
// cache, or one per core for a per-core cache.
struct CacheInstance {
  using Rep = std::uint32_t;
};

// How many physical cores there are.
using CoreCount = quantity::Count<Core>;
// How many logical CPUs there are.
using CpuCount = quantity::Count<Cpu>;
// How many instances of a cache level there are.
using CacheInstanceCount = quantity::Count<CacheInstance>;

// Is a cache's level, as sysfs numbers it: 1 for the cache nearest the
// core, up to the last level. It names a level, and orders the levels.
enum class CacheDepth : std::uint8_t {};

// What a cache holds, as sysfs's cache type names it.
enum class CacheType : std::uint8_t {
  // Data only: an L1d.
  kData,
  // Instructions only: an L1i.
  kInstruction,
  // Both data and instructions: L2 and beyond on current CPUs. Any other
  // type sysfs names maps here too.
  kUnified,
};

// One cache level of a group of cores.
struct CacheLevel {
  // 1 for the cache nearest the core, up to the last level (3 on most CPUs).
  CacheDepth level{};
  // Whether the level holds data, instructions or both. A level split in two
  // (L1d and L1i) is two CacheLevels.
  CacheType type = CacheType::kUnified;
  // The size of one instance, or 0 when unknown. A virtual machine may
  // describe its caches without their sizes, as Apple's Virtualization
  // framework does.
  quantity::Bytes size_bytes{0};
  // How many cores share one instance: 1 for a per-core cache.
  CoreCount cores_per_instance{1};
  // How many distinct instances the group's cores use. A per-core cache has
  // one per core. A shared cache has fewer: 32 cores in complexes of 4 use
  // 8 L3 slices.
  CacheInstanceCount instances;
};

// The cores of a node whose caches have the same sizes at every level. The
// P-cores and E-cores of a hybrid CPU form two groups.
struct CoreGroup {
  // The physical cores in the group, not counting their hardware threads.
  CoreCount cores;
  // The caches of each core, from L1 up, data before instruction.
  std::vector<CacheLevel> caches;
};

// The CPUs of one NUMA node.
struct CpuNode {
  // The node, by its number in sysfs.
  identity::NumaNode node{};
  // The model name, such as "AMD Ryzen Threadripper PRO 3975WX". The arm64
  // kernel gives no model name. There the name comes from the implementer
  // and part numbers, such as "ARM Neoverse-V2". An unknown part gives the
  // implementer and the part number: "Apple CPU, part 0x000". The name is
  // "unknown CPU" when procfs says neither.
  std::string model;
  // The physical cores of the node.
  CoreCount cores;
  // The hardware threads (logical CPUs) of the node. They are the cores
  // times the threads each core runs: 2 per core with SMT on.
  CpuCount threads;
  // The memory attached to the node, or 0 when unknown. A machine with no
  // NUMA in sysfs gives the whole machine's memory.
  quantity::Bytes memory_bytes{0};
  // The cache line size of the node's first CPU's L1, or 0 when unknown.
  // It is 64 bytes on x86-64. Memory moves between caches and DRAM in
  // lines.
  quantity::Bytes cache_line_bytes{0};
  // The node's cores grouped by their cache sizes, in order of their first
  // core. A node has one group unless it mixes kinds of core.
  std::vector<CoreGroup> core_groups;
};

// The CPUs of a sysfs CPU list ("0-3,32-35"), in order. Malformed ranges
// are skipped.
[[nodiscard]] std::vector<int> ParseCpuList(std::string_view list);

// Reads the machine's NUMA nodes with CPUs, in node order. It reads sysfs
// and procfs under `root`: "/" on a running system, or a test's own tree. A
// machine without NUMA in sysfs is one node, 0. It fails with kUnavailable
// when no CPU is described. It fails too when sysfs's node directory exists
// but cannot be read.
[[nodiscard]] std::expected<std::vector<CpuNode>, core::Error> ReadCpuNodes(
    const std::filesystem::path& root = "/");

// Returns the widest vector ISA the running CPU supports. The ISA tells how
// many rays or shading points one instruction processes. On amd64 it is one
// of:
// - "AVX-512": 16 float lanes, counting AVX-512F only;
// - "AVX2": 8 lanes, adding 256-bit integer instructions;
// - "AVX": 8 float lanes;
// - "SSE": 4 lanes.
// On arm64 it is "NEON", 4 float lanes, which umbra is built for there. The
// call is cheap, and the view is of a string literal.
[[nodiscard]] std::string_view CpuVectorIsa();

// Parses the NUMA node a device's sysfs numa_node file names. The text is a
// non-negative decimal, with an optional trailing newline. It returns
// nothing for a device attached to no node, which the kernel writes as -1.
// It returns nothing too for other text: empty, negative, or past int's
// range. A GPU's node is the one its PCIe link attaches to. The GPU's
// transfers reach that node's memory without crossing the interconnect.
[[nodiscard]] std::optional<base::identity::NumaNode> ParseNumaNode(
    std::string_view text);

}  // namespace umbra::base::machine

UMBRA_ASSUME_NONNULL_END
