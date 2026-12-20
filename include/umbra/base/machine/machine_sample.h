// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file samples the counters of the machine that the live progress
// shows under a phase's line
// (docs/adr/0074-the-progress-shows-the-machines-io.md). A bottleneck shows
// as a resource whose work waits: a disk that is busy, a network mount
// that is slow, a CPU quota spent, memory being reclaimed. A throughput or
// a CPU's use alone does not show it. The time spent waiting does.
//
// A sample holds cumulative counters, read at one instant. The progress
// keeps the samples of the last second, and shows the growth between the
// first and the last as rates and shares of the wall time. Every counter
// is the machine's, or its cgroup's, not umbra's alone. So a bottleneck
// that another process causes shows too.
//
// The sample holds the counters of each source. The progress shows two
// resources: the disk, and the network, whose sources are the network
// mounts and umbra's connections.
//
// - The disk: the machine's local block devices. /proc/diskstats counts
//   the sectors each block device read and wrote, 512 bytes each. Only whole
//   devices count, the ones /sys/block lists that are not virtual. A
//   partition's sectors count in its disk too. A loop or device-mapper device
//   reads and writes through a disk that counts its sectors already. The time
//   blocked is the `some` total of the cgroup's io.pressure (PSI): the wall
//   time during which a task of the cgroup waited for IO. PSI misses a wait
//   on a virtiofs mount. The process's wait sampler counts the time a
//   thread of umbra's process waited on one
//   (include/umbra/base/machine/wait_sampler.h). The sample holds it beside
//   the PSI total. The sampled waits of the render nodes of the same
//   machine, which their heartbeats carry, come apart
//   (include/umbra/base/machine/live_waits.h). The progress shows the
//   largest share of them all.
// - Network mounts: the network file systems, read through
//   include/umbra/base/machine/network_mounts.h.
//   - NFS. /proc/self/mountstats gives, for each NFS mount, the bytes read
//     from and written to the server, and the time the server took on each
//     READ and WRITE: their execute time, summed over the requests. Requests
//     overlap, so the time may exceed the wall time.
//   - SMB. /proc/fs/cifs/Stats gives the bytes of each share, when the
//     kernel has the cifs module. SMB has no time waited.
//   - Other network file systems have no counters, and count for nothing.
//   - The wait sampler counts the time a thread of umbra's process waited
//     on a FUSE network mount, such as sshfs.
// - umbra's connections: the bytes over its own connections, and the time
//   a send waited for room in a socket's buffer. The transport module counts
//   them (include/umbra/network/transport/connection.h). The app adds them to
//   the sample, since base depends on no other group.
//
// The CPU and the memory come from umbra's cgroup v2. In a container, the
// cgroup is the container's:
//
// - The CPU time the cgroup's threads ran: cpu.stat's `usage_usec`. Over
//   the CPUs umbra may use, it is how busy umbra keeps them. Those CPUs are
//   the lesser of the quota of cpu.max and the CPUs of umbra's affinity.
// - The time the quota held the cgroup's threads: cpu.stat's
//   `throttled_usec`. It counts only under a quota.
// - The time a thread was ready to run and had no CPU: the `some` total of
//   cpu.pressure.
// - The memory only swap or the OOM killer frees: `anon` plus `shmem` of
//   memory.stat. The page cache is left out, since the kernel drops it as
//   needed. Its limit is memory.max, or the machine's MemTotal of
//   /proc/meminfo without one.
// - The time a task waited for memory: the `some` total of memory.pressure.
//
// A counter whose source is missing is absent, never 0: a machine without
// cgroup v2 or PSI, without NFS, or without the cifs module.
//
// Each parser takes the text of its file, so that a test gives it a
// fixture. A sample reads a few small files. So it belongs on the
// progress's own thread, never on a device's thread or the render's hot
// path (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
//   const MachineSampler sampler;
//   const MachineSample sample = sampler.Sample();

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/machine/live_waits.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::machine {

// The bytes read and written by block devices, since the machine booted.
struct BlockBytes {
  // What the devices read.
  quantity::Bytes read{0};
  // What the devices wrote.
  quantity::Bytes written{0};
};

// Sums the sectors read and written by the devices `whole_devices` names,
// in `text`, the text of /proc/diskstats. A line too short to hold them is
// skipped.
[[nodiscard]] BlockBytes ParseDiskstats(
    std::string_view text, std::span<const std::string> whole_devices);

// Returns the total of the `some` line in `text`, the text of a PSI file.
// It returns none without such a line.
[[nodiscard]] std::optional<std::chrono::microseconds> ParsePsiSomeTotal(
    std::string_view text);

// Returns the value of `key` in `text`, the text of a file of keys and
// values such as cpu.stat: "throttled_usec 4500". It returns none without
// the key.
[[nodiscard]] std::optional<std::uint64_t> ParseKeyedValue(
    std::string_view text, std::string_view key);

// Returns the CPUs of the quota in `text`, the text of cpu.max: 2.5 for
// "250000 100000". It returns none for "max", no quota, or a text that
// holds none.
[[nodiscard]] std::optional<double> ParseCpuMax(std::string_view text);

// Returns the CPUs umbra may use: the lesser of `quota`, when there is one,
// and `affinity`, the CPUs it may run on.
[[nodiscard]] double UsableCpus(std::optional<double> quota, CpuCount affinity);

// Returns the limit in `text`, the text of memory.max. It returns none for
// "max", no limit.
[[nodiscard]] std::optional<quantity::Bytes> ParseMemoryMax(
    std::string_view text);

// Returns the machine's MemTotal in `text`, the text of /proc/meminfo, or
// none without it.
[[nodiscard]] std::optional<quantity::Bytes> ParseMemTotal(
    std::string_view text);

// Returns `anon` plus `shmem` in `text`, the text of memory.stat: the
// memory only swap or the OOM killer frees. It returns none without
// `anon`.
[[nodiscard]] std::optional<quantity::Bytes> ParseHeldMemory(
    std::string_view text);

// The cumulative counters of one IO resource. In is what the machine reads
// or receives. Out is what it writes or sends. Each is absent when its
// source is.
struct IoCounters {
  // What came in.
  std::optional<quantity::Bytes> in;
  // What went out.
  std::optional<quantity::Bytes> out;
  // The time spent waiting on the resource.
  std::optional<std::chrono::microseconds> blocked;
  // The time the wait sampler caught a thread of umbra's process waiting
  // on a FUSE mount of the resource
  // (include/umbra/base/machine/wait_sampler.h). The disk's is virtiofs,
  // and the network mounts' is a FUSE network mount.
  std::optional<std::chrono::microseconds> sampled_blocked;
};

// The cgroup's CPU counters. Each is absent when its source is.
struct CpuCounters {
  // The CPU time the cgroup's threads ran.
  std::optional<std::chrono::microseconds> usage;
  // The CPUs umbra may use, from the quota and the affinity.
  std::optional<double> cpus;
  // The time the quota held the cgroup. Absent without a quota.
  std::optional<std::chrono::microseconds> throttled;
  // The time a thread was ready to run and had no CPU.
  std::optional<std::chrono::microseconds> pressure;
};

// The cgroup's memory. Each is absent when its source is.
struct MemoryCounters {
  // The memory only swap or the OOM killer frees, now.
  std::optional<quantity::Bytes> held;
  // The cgroup's limit, or the machine's memory without one.
  std::optional<quantity::Bytes> limit;
  // The time a task waited for memory.
  std::optional<std::chrono::microseconds> stalled;
};

// The machine's counters at one instant.
struct MachineSample {
  // When the counters were read, on the steady clock.
  std::chrono::steady_clock::time_point time;
  // The local block devices.
  IoCounters disk;
  // The network file systems.
  IoCounters network_mounts;
  // umbra's connections, as the app adds them.
  IoCounters cluster_link;
  // The cgroup's CPU.
  CpuCounters cpu;
  // The cgroup's memory.
  MemoryCounters memory;
  // The render devices on the board, as the app adds them
  // (include/umbra/base/machine/live_devices.h).
  std::vector<LiveDevice> devices;
  // The machine's host name, as its render nodes name it on the board, as
  // the app adds it. The board's devices of this host are the machine's.
  identity::HostName host;
  // The render nodes' sampled waits on their board, as the app adds them
  // (include/umbra/base/machine/live_waits.h). Those of the render nodes of
  // `host` count on the machine's IO line.
  std::vector<LiveWaits> node_waits;
};

// Reads the machine's counters. It finds the files once, at construction:
// the cgroup's directory and the whole block devices.
class MachineSampler {
 public:
  // Finds the files to read.
  MachineSampler();

  // Reads the counters now. umbra's connections are left absent.
  [[nodiscard]] MachineSample Sample() const;

 private:
  // Reads the cgroup's CPU counters.
  [[nodiscard]] CpuCounters Cpu() const;
  // Reads the cgroup's memory.
  [[nodiscard]] MemoryCounters Memory() const;

  // The directory of umbra's cgroup v2, or empty without one.
  std::string cgroup_;
  // The names of the whole block devices that are not virtual.
  std::vector<std::string> whole_devices_;
};

}  // namespace umbra::base::machine

UMBRA_ASSUME_NONNULL_END
