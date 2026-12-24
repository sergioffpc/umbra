// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The live figures of a NUMA node, which its CPU device shows under a
// render phase (include/umbra/base/machine/live_devices.h):
//
// - Its memory: the node's memory that only swap or the OOM killer frees,
//   over its MemTotal, from the node's own meminfo,
//   sys/devices/system/node/node<N>/meminfo. It comes close to the memory
//   the machine's line counts for umbra's cgroup
//   (include/umbra/base/machine/machine_sample.h), for the whole node, kernel
//   memory included. The kernel's MemUsed would count the page cache, which
//   climbs toward the total on any host that has read files. So the used
//   memory is MemTotal - MemFree - (FilePages - Shmem) - SReclaimable.
//   FilePages is the page cache, and holds the shared memory, which only
//   swap frees. SReclaimable is the slab the kernel frees under pressure,
//   such as its caches of file names and inodes.
// - Its slowdown: "thermal" when the node's cores were held back by heat
//   since the last read. Each core counts these events in
//   sys/devices/system/cpu/cpu<K>/thermal_throttle/core_throttle_count. Only
//   x86 has them; elsewhere the slowdown is unknown.
//
// The parsers take text, so that tests give them text made by hand. A
// NodeMeter reads the files of a sysfs tree: "/" on a running system, or a
// test's own.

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
  // The memory only swap or the OOM killer frees, and MemTotal. Each is
  // none when the text lacks a field it needs.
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
