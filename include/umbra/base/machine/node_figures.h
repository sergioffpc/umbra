// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Reads how one NUMA node does while its device renders: how full its memory
// is, and whether heat slows its cores. This file owns what thermal throttling
// is, and what counts as used memory. A NUMA node is a group of cores with
// memory of its own (include/umbra/base/machine/cpu_topology.h). The live
// progress shows the figures on the line of the node's CPU device
// (include/umbra/base/machine/live_devices.h).
//
// Used memory. How much of the memory is in use sounds like the total minus
// what is free. On Linux that figure is misleading. The kernel fills free
// memory with copies of files that were read, the page cache
// (include/umbra/base/machine/io_wait.h). On a machine that has read many
// files, almost nothing is free, though the kernel would give the copies up as
// soon as a program asked for memory. So this file leaves out what the kernel
// can drop, and counts what it cannot. As long as a program holds that memory,
// the kernel can free it in only two ways:
//
// - with swap, it moves the memory out to a disk, if the machine is set up for
//   it;
// - with the OOM (out of memory) killer, it ends the program.
//
// The kernel describes a node's memory in its meminfo file,
// sys/devices/system/node/node<N>/meminfo. Four of its fields say what to leave
// out of the total, MemTotal:
//
// - MemFree is the memory nobody uses.
// - FilePages is the page cache.
// - Shmem is memory that programs share. The kernel counts it inside FilePages,
//   but cannot drop it, so it is put back.
// - SReclaimable is memory of the kernel's own that it can drop, such as its
//   lists of file names.
//
//   used = MemTotal − MemFree − (FilePages − Shmem) − SReclaimable
//
// With 16384 kB in total, 4096 free, 6144 of page cache of which 512 are
// shared, and 2048 that the kernel can drop, the used memory is 4608 kB. The
// machine's memory line counts almost the same, but only for umbra's cgroup and
// without the kernel's own memory
// (include/umbra/base/machine/machine_sample.h).
//
// Thermal throttling. A core that computes gives off heat. When it gets too
// hot, the processor protects itself: it slows the core down until it cools.
// This is thermal throttling. The render goes on and nothing fails, but it
// takes longer, so the progress has to show it. Each core counts how many times
// this happened, in
// sys/devices/system/cpu/cpu<K>/thermal_throttle/core_throttle_count. If the
// sum over the node's cores grew since the last read, heat held the node back
// in between, and its slowdown is "thermal". Only x86 processors have this
// counter. Elsewhere the slowdown is unknown.
//
// The parsers take text, so that tests give them text made by hand. A NodeMeter
// reads the files of a sysfs tree: "/" on a running system, or a test's own.

#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string_view>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::machine {

// A NUMA node's memory, as its meminfo gives it.
struct NodeMemory {
  // The used memory, by the formula of the file's description, and
  // MemTotal. Each is none when the text lacks a field it needs.
  std::optional<quantity::Bytes> used;
  std::optional<quantity::Bytes> total;
};

// Parses a node's meminfo, whose lines read "Node 0 MemTotal: 16384 kB".
[[nodiscard]] NodeMemory ParseNodeMeminfo(std::string_view text);

// The slowdown that two reads of a node's throttle count show: kThermal
// when the count grew from `before` to `now`, and kNone otherwise. None
// when `now` is none, as on a machine with no such count. A first read,
// with `before` none, shows kNone.
[[nodiscard]] std::optional<Slowdown> SlowdownSince(
    std::optional<std::uint64_t> before, std::optional<std::uint64_t> now);

// Reads the live figures of one NUMA node. Any thread reads them at any
// time.
class NodeMeter {
 public:
  // Finds the files of node `node` under `root`.
  explicit NodeMeter(identity::NumaNode node,
                     const std::filesystem::path& root = "/");

  // The node's memory, and whether its cores slowed down from heat since
  // the last read. The time waited is no figure of the node's.
  [[nodiscard]] LiveFigures Read() const;

 private:
  // The sum of the node's cores' throttle counts, or none without them.
  [[nodiscard]] std::optional<std::uint64_t> ThrottleCount() const;

  // The node's meminfo.
  std::filesystem::path meminfo_;
  // Each core's core_throttle_count.
  std::vector<std::filesystem::path> throttle_counts_;
  // Guards `last_count_`, which each read replaces.
  mutable std::mutex mutex_;
  // The throttle count of the last read, or none before the first.
  mutable std::optional<std::uint64_t> last_count_ UMBRA_GUARDED_BY(mutex_);
};

}  // namespace umbra::base::machine

UMBRA_ASSUME_NONNULL_END
