// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The CPUs of the machine, one entry per NUMA node with CPUs, as Linux
// describes them in sysfs: the model, the cores and threads, the memory
// attached to the node, and the caches, with the cores grouped by their cache
// sizes. A render device on the CPU is one NUMA node
// (docs/adr/0004-render-devices.md); `umbra devices` shows what this file
// reads.
//
// In a non-uniform memory access (NUMA) machine, memory is split among
// nodes: each node is a group of cores (a socket, or part of one when the
// firmware divides a socket into several nodes) with the memory controllers
// and DRAM attached to it. Every core can read every node's memory, but a
// read from its own node is local, while a read from another crosses the
// interconnect between the nodes: it takes longer, and it shares the
// interconnect's bandwidth with every other remote read. The kernel gives the
// relative cost of each pair of nodes as a distance: 10 for a node's own
// memory, and more for every other node's, about twice as much between
// sockets.
//
// Ray tracing is bound by memory latency more than by arithmetic: a ray's
// walk down a bounding volume hierarchy, the triangles it tests and the
// texels its hit shades from are scattered reads that no prefetcher
// predicts, each a cache miss that waits on DRAM. A renderer that left its
// render data on one node would make every core of the other nodes pay the
// remote latency on most of its misses. So umbra makes each node a device
// of its own: the device's threads run on its node's cores, it holds its own
// copy of the render data, allocated and first touched there, and while it
// renders it reads only that copy
// (docs/adr/0013-devices-render-from-their-own-memory.md). Placing a page is
// the kernel's work: see include/umbra/core/memory_policy.h.
//
// Within a node, cores are not all alike either. A core runs one or more
// hardware threads (simultaneous multithreading), which share its caches; a
// last-level cache is shared by a group of cores (a die, or a core complex);
// and a hybrid CPU mixes cores whose caches differ. The caches, and the
// widest vector ISA the cores run, tell how fast a node will render, which
// is why they are read and shown with the device.

#ifndef UMBRA_CORE_CPU_TOPOLOGY_H_
#define UMBRA_CORE_CPU_TOPOLOGY_H_

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core {

// What a cache holds, as sysfs's cache type names it.
enum class CacheType : std::uint8_t {
  // Data only: an L1d.
  kData,
  // Instructions only: an L1i.
  kInstruction,
  // Both: L2 and beyond on current CPUs, and any type sysfs names otherwise.
  kUnified,
};

// One cache level of a group of cores.
struct CacheLevel {
  // 1 for the cache nearest the core, up to the last level (3 on most CPUs).
  int level = 0;
  // Whether it holds data, instructions or both; a level split in two (L1d
  // and L1i) is two CacheLevels.
  CacheType type = CacheType::kUnified;
  // The size of one instance, in bytes, or 0 when unknown: a virtual machine
  // may describe its caches to the guest without their sizes, as Apple's
  // Virtualization framework does.
  std::uint64_t size_bytes = 0;
  // How many cores share one instance of it: 1 for a per-core cache.
  int cores_per_instance = 1;
  // How many distinct instances the group's cores use: one per core for a
  // per-core cache, fewer for a shared one (8 L3 slices for 32 cores in
  // complexes of 4).
  int instances = 0;
};

// Cores of a node whose caches have the same sizes at every level, as the
// P- and E-cores of a hybrid CPU do not.
struct CoreGroup {
  // The physical cores in the group, not counting their hardware threads.
  int cores = 0;
  // The caches of each core, from L1 up, data before instruction.
  std::vector<CacheLevel> caches;
};

// The CPUs of one NUMA node.
struct CpuNode {
  // The node's number in sysfs.
  int node = 0;
  // The model name ("AMD Ryzen Threadripper PRO 3975WX"). On arm64, whose
  // kernel gives no model name, the one its implementer and part numbers
  // stand for ("ARM Neoverse-V2"), or the implementer and the part number
  // when the part is not a known one ("Apple CPU, part 0x000"). "unknown
  // CPU" when procfs says neither.
  std::string model;
  // The physical cores of the node.
  int cores = 0;
  // The hardware threads (logical CPUs) of the node: cores times the
  // threads each runs, 2 per core with SMT on.
  int threads = 0;
  // The memory attached to the node, in bytes, or 0 when unknown; the whole
  // machine's on a machine with no NUMA in sysfs.
  std::uint64_t memory_bytes = 0;
  // The cache line size of its first CPU's L1, in bytes (64 on x86-64), or
  // 0 when unknown: the unit memory moves in between caches and DRAM.
  int cache_line_bytes = 0;
  // The node's cores grouped by their cache sizes, in order of their first
  // core; one group unless the node mixes kinds of core.
  std::vector<CoreGroup> core_groups;
};

// The machine's NUMA nodes with CPUs, in node order, read from the sysfs and
// procfs under `root` ("/" on a running system; a test passes a directory
// tree of its own). A machine without NUMA in sysfs is one node, 0. Fails
// with kUnavailable when no CPU is described, or when sysfs's node
// directory is there but cannot be read.
[[nodiscard]] std::expected<std::vector<CpuNode>, Error> ReadCpuNodes(
    const std::filesystem::path& root = "/");

// The widest vector ISA the running CPU supports. On amd64: "AVX-512" (16
// float lanes, counting AVX-512F only), "AVX2" (8 lanes, adding 256-bit
// integer instructions), "AVX" (8 float lanes) or "SSE" (4 lanes). On arm64:
// "NEON" (4 float lanes), the one umbra is built for there. It tells how many
// rays or shading points one instruction can process. Cheap; the view is of
// a string literal.
[[nodiscard]] std::string_view CpuVectorIsa();

// The NUMA node a device's sysfs numa_node file names, from its text: a
// non-negative decimal, optionally followed by a newline. Nothing for a
// device attached to no node, which the kernel writes as -1, and for text
// that is not such a number (empty, negative, or past int's range). A GPU's
// node is the one its PCIe link attaches to: the node whose memory its
// transfers reach without crossing the interconnect.
[[nodiscard]] std::optional<int> ParseNumaNode(std::string_view text);

}  // namespace umbra::core

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CORE_CPU_TOPOLOGY_H_
