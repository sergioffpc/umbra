// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Reads the processors of the machine: the groups their cores form, the memory
// that each group has beside it, and the caches of the cores. This file owns
// what a NUMA node is, and what a shared cache is. `umbra devices` shows what
// the file reads.
//
// NUMA nodes. The cores of a processor compute, and the data they compute with
// lies in memory chips. A machine with many cores is not built as one block of
// cores and one block of memory. It is built as several groups, and each group
// has some cores and some memory wired straight to them. Such a group is a NUMA
// node. NUMA stands for non-uniform memory access: how long a read takes
// depends on which node's memory it reads.
//
//        node 0                           node 1
//   ┌──────────────┐                 ┌──────────────┐
//   │    cores     │  interconnect   │    cores     │
//   │      │       ├─────────────────┤      │       │
//   │    memory    │                 │    memory    │
//   └──────────────┘                 └──────────────┘
//
// A program does not see the split. Every core can read every address. But a
// read is one of two kinds:
//
// - A local read stays inside the core's own node.
// - A remote read is of another node's memory. It crosses the interconnect, the
//   link between the nodes. So it takes longer, and it shares the link with
//   every other remote read of the machine.
//
// Linux gives the cost of each pair of nodes as a number, the distance. It is
// 10 from a node to its own memory, and more to any other node's: about 20
// between two sockets. A socket is the place of one processor chip on the
// machine's board. A node is a whole socket, or a part of one when the
// machine's firmware divides a socket into several nodes.
//
// Why it matters to a renderer. A renderer spends more time waiting for memory
// than computing. To find what a ray of light hits, a core reads a few boxes
// that enclose parts of the scene, then smaller boxes inside them, then
// triangles, then colors. Each read is somewhere else in memory, and no one can
// guess where before the read before it is done. So most reads wait for the
// memory chips. If the whole scene lay in node 0, the cores of every other node
// would pay the remote price on most of their reads.
//
// So umbra makes each node a render device of its own
// (docs/adr/0004-render-devices.md):
//
// - the device's threads run on the node's cores;
// - the device has its own copy of the render data, which lies in the node's
//   memory;
// - while the device renders, it reads only that copy
//   (docs/adr/0013-devices-render-from-their-own-memory.md).
//
// include/umbra/base/machine/memory_policy.h says how a piece of memory comes
// to lie on a chosen node.
//
// Shared caches. A cache is a small and fast memory close to a core. It keeps
// copies of what the core read last, so that a second read of the same data
// does not wait for the memory chips. There are several levels. Level 1 (L1) is
// the smallest, the fastest and the nearest to the core. Each further level is
// larger and slower. Some caches serve one core, and some are shared:
//
// - One core may run two threads at once. They are its hardware threads, and
//   they share all of its caches. The technique is simultaneous multithreading
//   (SMT). Linux calls each hardware thread a CPU, and so does this file.
// - A group of cores shares the last level.
//
// For example, 4 cores of 2 hardware threads each, which share one L3:
//
//   CPUs    0 1     2 3     4 5     6 7
//          core 0  core 1  core 2  core 3
//   L1, L2 [    ]  [    ]  [    ]  [    ]    one per core
//   L3     [                            ]    one for the 4 cores
//
// Threads that share a cache also share its room, so the size of a cache says
// little without the number of cores that use it. This file reads both. Some
// processors also mix two kinds of core, fast ones (P-cores) and economical
// ones (E-cores), with caches of different sizes. So the file groups the cores
// of a node by their cache sizes.
//
// It also gives the widest vector instructions of the processor. A vector
// instruction does the same operation on several numbers at once, each number
// in a lane of its own. More lanes mean more rays per instruction.

#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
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

// The logical CPUs of the nodes `nodes`, in order, each once. It reads sysfs
// under `root`, as ReadCpuNodes does: a machine without NUMA in sysfs is one
// node, 0, with every online CPU. Fails with kInvalidArgument when sysfs has no
// node of a number in `nodes`, and with kUnavailable as ReadCpuNodes does.
[[nodiscard]] std::expected<std::vector<int>, core::Error> CpusOfNodes(
    std::span<const identity::NumaNode> nodes,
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
