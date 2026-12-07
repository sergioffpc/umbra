// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How much of a phase's time was spent waiting on the disk, and how much IO
// umbra itself caused meanwhile, for the phases that read or write files:
// loading the stage and writing each render product
// (docs/adr/0023-phases-are-timed-and-reported.md). A slow load may be the
// parser's work or the disk's; these figures tell the two apart.
//
// Neither phase does its own IO. OpenUSD memory-maps a .usdc layer, so its
// reads happen as page faults inside the parser, and OpenImageIO writes the
// OpenEXR file through its own calls. So the figures come from the kernel,
// read once as the phase starts and once as it ends, and each is the growth
// of a counter between the two reads:
//
// - Blocked time, from the pressure stall information (PSI) of umbra's
//   cgroup v2: the `some` line of its `io.pressure` file counts, in µs, the
//   wall time during which at least one task of the cgroup was stalled
//   waiting for IO to complete. A thread idle on a condition variable or
//   waiting on a lock is not stalled on IO, so it adds nothing; a thread
//   whose page fault waits on the disk does. The cgroup is the one
//   /proc/self/cgroup names, under /sys/fs/cgroup. In a container it is the
//   container's, so the figure is umbra's own IO; outside one it is the
//   user's session, so other processes' IO counts too. Without cgroup v2,
//   with PSI disabled, or with the file unreadable, the blocked time is
//   absent, never estimated.
// - umbra's own counts, from getrusage(RUSAGE_SELF) over all its threads:
//   the major page faults, those that had to read their page from the disk
//   rather than find it in the page cache; and the blocks read from and
//   written to the block layer, in 512-byte units, which a read served by
//   the page cache does not count. A write counts as its pages are dirtied,
//   before the kernel writes them back, so a file written counts its bytes
//   whether or not its write was waited on.
//
// The two together tell a load that waited on a cold or throttled disk
// (blocked time near the phase's, bytes read and major faults high) from
// one that only parsed (both near zero, from a warm page cache).
//
//   const core::IoMeter io;
//   ... the phase ...
//   const core::IoFigures figures = io.Read();

#ifndef UMBRA_CORE_IO_WAIT_H_
#define UMBRA_CORE_IO_WAIT_H_

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core {

// What a phase waited on IO, and the IO umbra caused during it.
struct IoFigures {
  // The wall time during which at least one task of umbra's cgroup was
  // stalled on IO; none when the cgroup's PSI cannot be read.
  std::optional<std::chrono::duration<double>> blocked;
  // The page faults of umbra's threads that read their page from the disk.
  std::uint64_t major_faults = 0;
  // The bytes umbra's threads read from the block layer: none of those the
  // page cache served.
  std::uint64_t read_bytes = 0;
  // The bytes umbra's threads wrote to the block layer, counted as their
  // pages were dirtied.
  std::uint64_t written_bytes = 0;
};

// "blocked on IO 312 ms; 1,204 major faults, 41.0 MiB read, 0 B written",
// or "blocked on IO unknown; ..." without PSI: the figures of a phase's
// debug line.
[[nodiscard]] std::string FormatIoFigures(const IoFigures& figures);

// The IO counters of the kernel, read as a phase starts; Read() gives their
// growth since. Each read opens and parses two small files, so a meter
// belongs where a phase is timed, never on a device's thread or the render's
// hot path (docs/adr/0003-no-allocations-on-the-hot-path.md).
class IoMeter {
 public:
  // Reads the counters: the phase's start.
  IoMeter();

  // The figures from the meter's construction to now, the blocked time
  // from the same cgroup's file as at the start; reads the counters again.
  [[nodiscard]] IoFigures Read() const;

 private:
  // The counters at one instant.
  struct Sample {
    // The `some` total of the cgroup's io.pressure, in µs; none without PSI.
    std::optional<std::uint64_t> stalled_us;
    // getrusage's ru_majflt: the major page faults since umbra started.
    std::uint64_t major_faults = 0;
    // Its ru_inblock: the blocks read since, of 512 bytes each.
    std::uint64_t read_blocks = 0;
    // Its ru_oublock: the blocks written since, of 512 bytes each.
    std::uint64_t written_blocks = 0;
  };

  // The counters now, the stall total from `pressure_path`'s file.
  [[nodiscard]] static Sample Take(const std::string& pressure_path);

  // The cgroup's io.pressure file, found at construction; empty when
  // umbra's cgroup v2 is unknown.
  std::string pressure_path_;
  // The counters at construction.
  Sample start_;
};

}  // namespace umbra::core

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CORE_IO_WAIT_H_
