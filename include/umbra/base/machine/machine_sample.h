// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Reads the counters that show, while umbra renders, what the machine waits
// for. This file owns how the growth of a counter becomes a rate or a share.
// The live progress draws the figures under the line of the phase in progress
// (docs/adr/0074-the-progress-shows-the-machines-io.md).
//
// Counter growth. The kernel does not say "the disk reads 150 MB/s". It says
// how many bytes the disk has read since the machine started, and that number
// only rises. One reading of it says nothing of now. Two readings do: their
// difference is what happened between them. Divided by the time between them,
// it is a rate. When the counter is itself a time, it is a share:
//
//   read at              10.0 s       11.0 s      difference in 1 s
//   bytes read        5,000 MB     5,150 MB       150 MB/s
//   time blocked        2.00 s       2.18 s       0.18 s, or 18%
//
// So a sample is the value of every counter at one instant. The progress takes
// a sample every 100 ms, keeps those of the last second, and shows the growth
// from the first to the last.
//
// Waiting, not traffic. What holds a render back is a bottleneck: the one part
// that all the others wait for. A rate does not show it. 150 MB/s may be all
// that a disk can do, or all that umbra asked for. The time spent waiting does
// show it. So for each resource, the sample holds a time spent waiting beside
// the traffic. Most counters are of the whole machine, or of all of umbra's
// cgroup. So a bottleneck that another program causes shows too.
//
// The disk. This is the traffic of the disks of the machine:
//
// - /proc/diskstats counts, for each block device, the sectors of 512 bytes it
//   read and wrote. A block device is a disk, or something that behaves as one.
//   Only whole disks count, or bytes would count twice. A partition is a part
//   of a disk that counts already. A virtual device, such as a loop device,
//   reads and writes through a real disk. The whole disks are the entries of
//   /sys/block that are not virtual.
// - The time blocked is the `some` total of io.pressure, the pressure stall
//   information (PSI) of umbra's cgroup. It is how long at least one thread
//   waited for IO (include/umbra/base/machine/io_wait.h).
// - PSI misses a wait on a virtiofs mount. umbra's own wait sampler counts
//   those (include/umbra/base/machine/wait_sampler.h).
//
// The network mounts. These are the file servers that the machine reads and
// writes:
//
// - NFS and SMB have counters of their bytes, and NFS of the time its requests
//   took (include/umbra/base/machine/network_mounts.h). Requests overlap and
//   each counts its own time, so the total may grow by more than 1 s per
//   second. SMB has no such time.
// - A wait on a FUSE network mount, such as sshfs, comes from the wait sampler.
// - Other network file systems have no counters, and count for nothing.
//
// umbra's connections. The bytes that umbra's own processes send each other,
// and the time a send waited for room to leave. The transport module counts
// them (include/umbra/network/transport/connection.h). The app adds them to the
// sample, because `base` depends on no other group of modules.
//
// The render nodes of the same machine are other processes, and sample their
// own waits. Those arrive with their heartbeats
// (include/umbra/base/machine/live_waits.h). For each resource, the progress
// shows the largest share that any source gives. The sources overlap, so it
// does not add them.
//
// The processors and the memory. These are the figures of umbra's cgroup, the
// group of processes that Linux limits together (src/base/machine/cgroup.h).
// include/umbra/base/machine/system_figures.h explains the limits:
//
// - The processor time spent: `usage_usec` of cpu.stat. Compared with the CPUs
//   that umbra may use, it says how busy umbra keeps them. Those CPUs are the
//   lesser of the quota of cpu.max and the CPUs of umbra's affinity.
// - The periods of the quota, and those in which it stopped the cgroup:
//   `nr_periods` and `nr_throttled` of cpu.stat. They count only under a quota.
// - The time a thread was ready to run and had no processor: cpu.pressure.
// - The memory in use that the kernel cannot drop: `anon` plus `shmem` of
//   memory.stat, what programs allocated and what they share. The page cache is
//   left out, for the reason that include/umbra/base/machine/node_figures.h
//   gives.
// - The limit of the memory: memory.max, or without one the machine's MemTotal
//   of /proc/meminfo.
// - The time a thread waited for memory: memory.pressure.
//
// A counter that the machine does not have is absent, never 0. A machine may
// have no cgroup v2, no PSI, no NFS, or no kernel module for SMB.
//
// Each parser takes the text of its file, so that a test gives it a text of its
// own. A sample reads a few small files. So it belongs on the progress's own
// thread, never on a device's thread or the render's hot path
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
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
#include "umbra/base/machine/system_figures.h"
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

// Returns the periods of the CPU quota in `text`, the text of cpu.stat:
// `nr_periods` and `nr_throttled`. It returns none without both.
[[nodiscard]] std::optional<QuotaPeriods> ParseQuotaPeriods(
    std::string_view text);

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
// memory in use that the kernel cannot drop. It returns none without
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
  // The periods of the quota, and those in which it stopped the cgroup.
  // Absent without a quota.
  std::optional<QuotaPeriods> quota_periods;
  // The time a thread was ready to run and had no CPU.
  std::optional<std::chrono::microseconds> pressure;
};

// The cgroup's memory. Each is absent when its source is.
struct MemoryCounters {
  // The memory in use now that the kernel cannot drop.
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
