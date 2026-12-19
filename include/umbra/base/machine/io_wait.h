// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file measures the IO of the phases that read or write files: loading
// the stage and writing each render product
// (docs/adr/0023-phases-are-timed-and-reported.md). It gives how much of a
// phase's time was spent waiting on the disk. It also gives how much IO
// umbra itself caused meanwhile. A slow load may be the parser's work or
// the disk's. These figures tell the two apart.
//
// Neither phase does its own IO. OpenUSD memory-maps a .usdc layer, so its
// reads happen as page faults inside the parser. OpenImageIO writes the
// OpenEXR file through its own calls. So the figures come from the kernel.
// The meter reads the kernel's counters once as the phase starts and once
// as it ends. Each figure is the growth of a counter between the two reads:
//
// - Blocked time comes from the pressure stall information (PSI) of umbra's
//   cgroup v2. The `some` line of its `io.pressure` file counts a wall time
//   in µs. During that time, at least one task of the cgroup was stalled
//   waiting for IO to complete.
//   - A thread idle on a condition variable or a lock is not stalled on IO.
//     It adds nothing. A thread whose page fault waits on the disk adds.
//   - The cgroup is the one /proc/self/cgroup names, under /sys/fs/cgroup.
//     In a container, it is the container's, so the figure is umbra's own
//     IO. Outside one, it is the user's session, so other processes' IO
//     counts too.
//   - Without cgroup v2, with PSI disabled, or with the file unreadable, the
//     blocked time is absent. It is never estimated.
// - umbra's own counts come from getrusage(RUSAGE_SELF), over all its
//   threads.
//   - The major page faults: those that read their page from the disk,
//     not the page cache.
//   - The blocks read from and written to the block layer, in 512-byte
//     units. A read the page cache serves does not count.
//   - A write counts as its pages are dirtied, before the kernel writes
//     them back. So a written file counts its bytes whether or not its
//     write was waited on.
// - The bytes read from and written to the machine's NFS and SMB mounts
//   come from their own counters (include/umbra/base/machine/network_mounts.h).
//   A network file system never reaches the block layer, so getrusage misses
//   them. They are the whole machine's, every process and every such mount
//   summed. Without such a mount, they are absent.
//
// The two together tell two kinds of load apart. A load that waited on a
// cold or throttled disk has blocked time near the phase's, and many bytes
// read and major faults. A load that only parsed, from a warm page cache,
// has both near zero.
//
//   const IoMeter io;
//   ... the phase ...
//   const IoFigures figures = io.Read();

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

#include "umbra/base/core/safety.h"
#include "umbra/base/machine/network_mounts.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::machine {

// What a phase waited on IO, and the IO umbra caused during it.
struct IoFigures {
  // The wall time during which at least one task of umbra's cgroup was
  // stalled on IO. None when the cgroup's PSI cannot be read.
  std::optional<std::chrono::duration<double>> blocked;
  // The page faults of umbra's threads that read their page from the disk.
  std::uint64_t major_faults = 0;
  // The bytes umbra's threads read from the block layer. Reads the page
  // cache served do not count.
  quantity::Bytes read_bytes{0};
  // The bytes umbra's threads wrote to the block layer, counted as their
  // pages were dirtied.
  quantity::Bytes written_bytes{0};
  // The bytes the machine read from its NFS and SMB servers. None when the
  // machine has no such mount.
  std::optional<quantity::Bytes> network_read_bytes;
  // The bytes the machine wrote to its NFS and SMB servers. None when the
  // machine has no such mount.
  std::optional<quantity::Bytes> network_written_bytes;
};

// Formats the figures of a phase's debug line. Without PSI the blocked time
// reads "unknown". The network bytes follow when the machine has a network
// mount. An example:
//
//   blocked on IO 312 ms; 1,204 major faults, 41 MiB read, 0 B written;
//   1.2 GiB read from network mounts, 0 B written to network mounts
[[nodiscard]] std::string FormatIoFigures(const IoFigures& figures);

// The IO counters of the kernel, read as a phase starts. Read() gives their
// growth since then. Construction opens and parses a few small files, and
// each Read() all but one. So a meter belongs where a phase is timed. It never
// runs on a device's thread or the render's hot path
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
class IoMeter {
 public:
  // Reads the counters: the phase's start.
  IoMeter();

  // Returns the figures from the meter's construction to now. It reads the
  // counters again. The blocked time comes from the same cgroup's file as
  // at the start.
  [[nodiscard]] IoFigures Read() const;

 private:
  // The counters at one instant.
  struct Sample {
    // The `some` total of the cgroup's io.pressure, in µs. None without PSI.
    std::optional<std::uint64_t> stalled_us;
    // getrusage's ru_majflt: the major page faults since umbra started.
    std::uint64_t major_faults = 0;
    // getrusage's ru_inblock: the blocks read since then, of 512 bytes each.
    std::uint64_t read_blocks = 0;
    // getrusage's ru_oublock: the blocks written since then, of 512 bytes
    // each.
    std::uint64_t written_blocks = 0;
    // The bytes each NFS and SMB mount of the machine moved since it was
    // mounted.
    NetworkMountBytes network;
  };

  // Reads the counters now. The stall total comes from the file at
  // `pressure_path`.
  [[nodiscard]] static Sample Take(const std::string& pressure_path);

  // The cgroup's io.pressure file, found at construction. It is empty when
  // umbra's cgroup v2 is unknown.
  std::string pressure_path_;
  // The counters at construction.
  Sample start_;
};

}  // namespace umbra::base::machine

UMBRA_ASSUME_NONNULL_END
