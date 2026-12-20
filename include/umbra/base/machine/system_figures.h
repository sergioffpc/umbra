// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file reads the figures of the machine that a run's hints read
// (docs/adr/0025-a-run-ends-with-measured-hints.md). The figures are the
// state of the system that explains a figure of the run. They come from
// the system itself. A hint needs both. A frame that ran slowly is no hint.
// A frame that ran slowly while the container's CPU limit throttled it is.
//
// Most figures come from umbra's cgroup v2 (src/base/machine/cgroup.h). In a
// container, that cgroup is the container's. So its limits are the ones
// `podman run --memory` and `--cpus` set:
//
// - The memory limit, memory.max, and how often the cgroup reached it: the
//   `max` count of memory.events. At the limit, the kernel reclaims the
//   cgroup's pages. A page umbra reads again then comes back from the disk.
//   That is a major page fault, which getrusage counts.
// - The memory pressure, memory.pressure's `some` total. It is the wall
//   time during which a task of the cgroup waited for memory. Reclaim and
//   faults on reclaimed pages count.
// - The CPU pressure, cpu.pressure's `some` total. It is the wall time
//   during which a task of the cgroup was ready to run and had no CPU.
// - The CPU time the cgroup's threads ran: cpu.stat's `usage_usec`. Over
//   the frame's time, it is the CPUs umbra used.
// - The CPU limit, cpu.max, as "quota period". The cgroup may run for
//   `quota` µs of CPU time in each `period` µs of wall time. So it has
//   quota / period CPUs. "max" is no limit. Once the quota of a period is
//   spent, every thread of the cgroup waits for the next period. The
//   `throttled_usec` of cpu.stat counts that wait.
// - The CPUs umbra may run on, its affinity (sched_getaffinity). A
//   container's --cpuset-cpus narrows it, and --cpus does not.
//
// The live progress reads the same files
// (include/umbra/base/machine/machine_sample.h). In a container, they are the
// container's. Outside one, the cgroup is the user's session, so other
// processes of the session count too.
//
// The file system a file is on is in include/umbra/base/machine/file_system.h.
//
// A meter reads the counters as a frame starts. Read() gives their growth
// since then, and the limits as they are at the read. Each read opens and
// parses a few small files. So a meter belongs where a frame is timed. It
// never runs on a device's thread or the render's hot path
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
//   const SystemMeter system;
//   ... the frame ...
//   const SystemFigures figures = system.Read();

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

#include "umbra/base/core/safety.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::machine {

// Is the tag of the major page faults of umbra's threads: the faults that
// read their page from the disk.
struct MajorFault {
  using Rep = std::uint64_t;
};

// Is the tag of the times a cgroup's memory reached its limit.
struct MemoryLimitHit {
  using Rep = std::uint64_t;
};

// How many major page faults there were.
using MajorFaultCount = quantity::Count<MajorFault>;
// How many times a cgroup's memory reached its limit.
using MemoryLimitHitCount = quantity::Count<MemoryLimitHit>;

// The state of the system over a span of a run, a frame.
struct SystemFigures {
  // The page faults of umbra's threads that read their page from the disk.
  MajorFaultCount major_faults;
  // The wall time during which a task of umbra's cgroup waited for memory.
  // None when the cgroup's PSI cannot be read.
  std::optional<std::chrono::duration<double>> memory_stalled;
  // The cgroup's memory limit. None when the cgroup has no limit or the
  // limit cannot be read.
  std::optional<quantity::Bytes> memory_limit;
  // The times the cgroup's memory reached that limit.
  MemoryLimitHitCount memory_limit_reached;
  // The cgroup's CPU limit, in CPUs: 2.5 for a quota of 250 ms in each
  // period of 100 ms. None when the cgroup has no limit or the limit
  // cannot be read.
  std::optional<double> cpu_limit;
  // The wall time during which that limit held umbra's threads back.
  std::chrono::duration<double> throttled{0};
  // The CPUs umbra may run on, or 0 when they cannot be read.
  CpuCount cpus;
  // The wall time during which a task of umbra's cgroup was ready to run
  // and had no CPU. None when the cgroup's PSI cannot be read.
  std::optional<std::chrono::duration<double>> cpu_pressure;
  // The CPU time the threads of umbra's cgroup ran, on every CPU. None when
  // the cgroup's cpu.stat cannot be read.
  std::optional<std::chrono::duration<double>> cpu_usage;
};

// The counters of the system, read as a frame starts. Read() gives their
// growth since then.
class SystemMeter {
 public:
  // Reads the counters: the span's start.
  SystemMeter();

  // Returns the figures from the meter's construction to now. It reads the
  // counters again from the same cgroup's files.
  [[nodiscard]] SystemFigures Read() const;

 private:
  // The counters at one instant.
  struct Sample {
    // getrusage's ru_majflt: the major page faults since umbra started.
    MajorFaultCount major_faults;
    // The `some` total of memory.pressure. None without PSI.
    std::optional<std::chrono::microseconds> memory_stalled;
    // The `max` count of memory.events.
    MemoryLimitHitCount memory_limit_reached;
    // The `throttled_usec` of cpu.stat.
    std::chrono::microseconds throttled{};
    // The `some` total of cpu.pressure. None without PSI.
    std::optional<std::chrono::microseconds> cpu_pressure;
    // The `usage_usec` of cpu.stat. None without the file.
    std::optional<std::chrono::microseconds> cpu_usage;
  };

  // Reads the counters now, from the files of the cgroup at `directory`.
  [[nodiscard]] static Sample Take(const std::string& directory);

  // The cgroup's directory, found at construction. It is empty when umbra's
  // cgroup v2 is unknown.
  std::string directory_;
  // The counters at construction.
  Sample start_;
};

}  // namespace umbra::base::machine

UMBRA_ASSUME_NONNULL_END
