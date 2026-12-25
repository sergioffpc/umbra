// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Reads what the system did to umbra while a frame rendered: whether it ran out
// of the memory or the processor time that it is allowed. This file owns what
// CPU throttling is, and what memory reclaim is.
//
// The problem. A frame rendered slowly. That alone is no help to the user. "The
// container's CPU limit stopped umbra in a third of its periods" is. umbra
// ends a run with hints of this kind
// (docs/adr/0025-a-run-ends-with-measured-hints.md), and each needs two
// figures: one of the run, and one of the system that explains it. This file
// gives the second.
//
// The limits are those of umbra's cgroup, the group of processes that Linux
// limits together (src/base/machine/cgroup.h). In a container it is the
// container's, so the limits are those that `podman run --memory` and `--cpus`
// set. Outside a container it is the user's session, and other programs of the
// session count too. The names in parentheses below are the files of the
// cgroup.
//
// CPU throttling. A CPU limit of 2.5 CPUs does not reserve two and a half
// processors. The kernel gives the cgroup a quota of processor time to spend in
// each period, such as 250 ms in each 100 ms (cpu.max). Every thread that runs
// spends from the same quota. When the quota is spent, the kernel stops all the
// threads of the cgroup until the next period starts. This is CPU throttling.
// With 10 threads, each running on a processor of its own, the 250 ms last
// 25 ms of each period:
//
//   │ period 1, 100 ms   │ period 2, 100 ms   │
//   │█████░░░░░░░░░░░░░░░│█████░░░░░░░░░░░░░░░│
//    run  all wait         run  all wait
//    25   75 ms            25   75 ms
//
// With the quota q and the period p, the limit is
//
//   CPUs = q / p
//
// How much throttling there was. The kernel counts the periods that passed, and
// those in which the quota stopped the cgroup (`nr_periods` and `nr_throttled`
// of cpu.stat). The throttled share of a span is
//
//   share = growth of nr_throttled / growth of nr_periods
//
// In the drawing above, both periods were throttled: 100%. A period counts
// whole, even when the quota ran out in its last millisecond, and even when the
// kernel stopped the cgroup on some processors only. So the share is mostly
// above the share of the time that umbra was stopped: it says how often the
// limit stopped umbra, and not for how long. One kind of stop is left out: one
// that ends inside its period, because another processor gave back time that it
// did not use. Once the cgroup has nothing to run, the kernel soon stops
// counting periods.
//
// The kernel also gives a throttled time (`throttled_usec`), which is not a
// time on the clock. The kernel stops the cgroup on each processor by itself,
// and adds up the times of all the processors. In the drawing, 10 processors
// are stopped for 75 ms of each period. The throttled time then grows by 750 ms
// in 100 ms. So umbra reports that time, and draws no share from it.
//
// Memory reclaim. A cgroup may also have a memory limit (memory.max). When its
// processes ask for more, the kernel does not refuse at once. It takes back
// pages that the cgroup holds and that it can get again, such as pages of files
// that were read. This is memory reclaim. The program goes on, but it pays
// later. When it needs such a page again, the page has to come back from the
// disk, which is a major page fault (include/umbra/base/machine/io_wait.h). A
// render short of memory may spend its time on pages that go and come back. So
// three figures tell of it:
//
// - how many times the cgroup reached its limit (the `max` count of
//   memory.events);
// - how long at least one thread waited for memory (memory.pressure). It is a
//   time of pressure stall information, PSI, which
//   include/umbra/base/machine/io_wait.h explains;
// - umbra's major page faults, from getrusage.
//
// Whether the processors were shared. Three more figures tell whether umbra had
// the processors to itself:
//
// - The CPUs umbra may run on, its affinity (sched_getaffinity). The option
//   --cpuset-cpus of a container narrows them. --cpus does not: it sets the
//   quota.
// - The processor time that the threads of the cgroup spent (`usage_usec` of
//   cpu.stat). Divided by the frame's time, it is the number of CPUs in use.
//   30 s of processor time in a frame of 10 s is 3 CPUs.
// - How long at least one thread was ready to run and had no processor
//   (cpu.pressure).
//
// When to read. A meter reads the counters as a frame starts. Read() gives how
// much each grew since then, and the limits as they are at that moment. Each
// read opens and parses a few small files. So a meter belongs where a frame is
// timed. It never runs on a device's thread or the render's hot path
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// The live progress reads the same files, through
// include/umbra/base/machine/machine_sample.h.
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
#include "umbra/base/quantity/fraction.h"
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

// Is the tag of the periods of a cgroup's CPU quota.
struct QuotaPeriod {
  using Rep = std::uint64_t;
};

// How many periods of a cgroup's CPU quota there were.
using QuotaPeriodCount = quantity::Count<QuotaPeriod>;

// The kernel's counts of the periods of a cgroup's CPU quota: since the cgroup
// was made, or over a span. Both stay 0 without a quota.
struct QuotaPeriods {
  // The periods that passed, `nr_periods` of cpu.stat.
  QuotaPeriodCount passed;
  // Those in which the quota stopped the cgroup, `nr_throttled`.
  QuotaPeriodCount throttled;

  // Counts are equal when both numbers are.
  [[nodiscard]] friend bool operator==(const QuotaPeriods& lhs,
                                       const QuotaPeriods& rhs) = default;
};

// Returns how much the counts grew from `start` to `end`, 0 for a count that
// fell. None when either is.
[[nodiscard]] std::optional<QuotaPeriods> GrowthOf(
    const std::optional<QuotaPeriods>& start,
    const std::optional<QuotaPeriods>& end);

// Returns the share of the periods of `span` in which the quota stopped the
// cgroup. 0 when no period passed.
[[nodiscard]] quantity::Fraction ThrottledShare(const QuotaPeriods& span);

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
  // The throttled time: how long that limit stopped the cgroup, added up by
  // the kernel over the CPUs. So it may be longer than the span. 0 when it
  // cannot be read.
  std::chrono::duration<double> throttled{0};
  // The periods of the CPU quota over the span, and those in which it stopped
  // the cgroup. None when they cannot be read.
  std::optional<QuotaPeriods> quota_periods;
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
    // The `nr_periods` and `nr_throttled` of cpu.stat. None without them.
    std::optional<QuotaPeriods> quota_periods;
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
