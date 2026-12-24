// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Measures how long a phase waited for files, and how much umbra read and wrote
// meanwhile. This file owns what pressure stall information is, and what the
// page cache is.
//
// The problem. Loading a scene took 40 s. Either umbra was busy for 40 s making
// sense of the files, or it stood still while a disk delivered them. The clock
// shows the same 40 s for both, and the remedies differ: a faster processor for
// one, a faster disk for the other. The phases measured here are those that
// read or write files: loading the stage, writing a render product and writing
// a checkpoint (docs/adr/0023-phases-are-timed-and-reported.md). Reading and
// writing files is input and output, IO for short.
//
// umbra cannot time the reads itself, because other libraries make them.
// OpenUSD reads the scene, and OpenImageIO writes the images. So the figures
// come from the kernel, which every read and write goes through. The kernel
// keeps counters that only grow. The meter reads them as the phase starts and
// again as it ends, and the difference is the phase's
// (include/umbra/base/machine/machine_sample.h).
//
// The page cache. A disk is far slower than memory. So when Linux reads a part
// of a file, it keeps that part in memory that no program is using. This is the
// page cache, since Linux handles memory in blocks called pages
// (include/umbra/base/machine/memory_policy.h). A later read of the same part
// is served from memory, and no disk is involved. This is why the second load
// of a scene is often much faster than the first. The kernel empties the cache
// when a program needs the memory.
//
// Page faults. A program can also read a file with no call to read it. It maps
// the file: the kernel gives it a range of addresses that stands for the file's
// contents. OpenUSD maps the .usdc files of a scene. There is no data behind
// the addresses at first. When a thread reads one whose page is not there, the
// processor stops the thread and calls the kernel, which brings the page. That
// is a page fault. There are two kinds:
//
// - in a minor fault, the page is already in memory, as in the page cache;
// - in a major fault, the kernel has to read the page from the disk first, and
//   the thread waits for it.
//
// So many major faults mean that a phase read cold data from a disk.
//
// Pressure stall information. The kernel itself measures how long threads stand
// still for want of a resource: IO, memory or a processor. This is pressure
// stall information, PSI. For each group of processes, such as a container
// (src/base/machine/cgroup.h), it keeps a total of the time during which at
// least one thread was stalled. Linux calls that total `some`. Take two
// threads, where `█` runs, `░` waits for a disk, and each column is 1 ms:
//
//   thread A   ███░░░░░███████████     waits  5 ms
//   thread B   ██████░░░░░████░░██     waits  7 ms
//   some          └──────┘    └┘       grows 10 ms
//
// `some` grows by 10 ms and not by 12, because the 2 ms that both wait count
// once. So it is a time of the clock on the wall, and it can be compared with
// the time of the phase. A phase of 40 s in which `some` grew by 36 s spent 90%
// of its time with a thread waiting for IO.
//
// - Only a wait for IO counts here. A thread that waits for another thread, or
//   for work to do, adds nothing.
// - In a container, the figure is the container's, which is umbra's own.
//   Outside one, the group is the user's session, so other programs' waits
//   count too.
// - Some systems have no PSI. The blocked time is then absent. It is never
//   estimated.
//
// Waits that PSI misses. Some file systems are served by a program outside the
// kernel (FUSE), or by the host of a virtual machine (virtiofs). PSI misses
// most of the time spent waiting on them, for a reason that
// include/umbra/base/machine/thread_wait.h gives. So while a meter lives, a
// thread of umbra looks at the others every 10 ms, and counts those it finds
// waiting on such a file (include/umbra/base/machine/wait_sampler.h). A wait on
// virtiofs counts toward the disk, and a wait on a FUSE network mount toward
// the network. Where the kernel hides what threads wait on, these times are
// absent.
//
// How much was read and written. Two more sources count it:
//
// - getrusage(RUSAGE_SELF) counts for umbra alone, over all its threads: its
//   major faults, and the blocks of 512 bytes it read from and wrote to disks.
//   A read that the page cache serves does not count. A write counts when the
//   data goes into the page cache, before the kernel puts it on the disk. So a
//   written file counts in full, whether or not umbra waited for it.
// - getrusage does not count files on an NFS or SMB server, across a network.
//   Their bytes come from counters of the network mounts, which cover every
//   program of the machine (include/umbra/base/machine/network_mounts.h). They
//   are absent on a machine with no such mount.
//
// Together the figures tell the two loads of the example apart. A load that
// waited on a disk has a blocked time near the phase's own, many major faults
// and many bytes read. A load that was busy with files already in the page
// cache has all of them near zero.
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
#include "umbra/base/machine/file_system.h"
#include "umbra/base/machine/network_mounts.h"
#include "umbra/base/machine/system_figures.h"
#include "umbra/base/machine/wait_sampler.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::machine {

// What a phase waited on IO, and the IO umbra caused during it.
struct IoFigures {
  // The wall time during which at least one task of umbra's cgroup was
  // stalled on IO. None when the cgroup's PSI cannot be read.
  std::optional<std::chrono::duration<double>> blocked;
  // The page faults of umbra's threads that read their page from the disk.
  MajorFaultCount major_faults;
  // The bytes umbra's threads read from disks. Reads the page cache served
  // do not count.
  quantity::Bytes read_bytes{0};
  // The bytes umbra's threads wrote to disks, counted as they went into
  // the page cache.
  quantity::Bytes written_bytes{0};
  // The bytes the machine read from its NFS and SMB servers. None when the
  // machine has no such mount.
  std::optional<quantity::Bytes> network_read_bytes;
  // The bytes the machine wrote to its NFS and SMB servers. None when the
  // machine has no such mount.
  std::optional<quantity::Bytes> network_written_bytes;
  // The time the wait sampler caught a thread of umbra waiting on a
  // virtiofs mount. It is a wall time, in steps of 10 ms at most. None
  // when the sampler has no source.
  std::optional<std::chrono::duration<double>> sampled_disk_blocked;
  // The same time for a FUSE network mount.
  std::optional<std::chrono::duration<double>> sampled_network_blocked;
};

// Returns the sampled time of `figures` that belongs to a phase whose file
// is on `file_system`: the time of the resource that a wait on the file
// counts toward (WaitResourceOf). It is the disk's for virtiofs, and the
// network's for a FUSE network mount. It returns none for a file on any
// other file system, and when the sampler has no source.
[[nodiscard]] std::optional<std::chrono::duration<double>> SampledBlockedOn(
    const IoFigures& figures, const FileSystem& file_system);

// Returns the time that a phase of `figures`, whose file is on
// `file_system`, was blocked on IO. It is the larger of the PSI time,
// `blocked`, and the sampled time (SampledBlockedOn). The two may overlap,
// so they do not add up. It returns none when neither time has a source.
[[nodiscard]] std::optional<std::chrono::duration<double>> BlockedOn(
    const IoFigures& figures, const FileSystem& file_system);

// Formats the figures of a phase's debug line. Without PSI the blocked time
// reads "unknown". The network bytes follow when the machine has a network
// mount. An example:
//
//   blocked on IO 312 ms; 1,204 major faults, 41 MiB read, 0 B written;
//   1.2 GiB read from network mounts, 0 B written to network mounts
[[nodiscard]] std::string FormatIoFigures(const IoFigures& figures);

// The IO counters of the kernel, read as a phase starts. Read() gives their
// growth since then. Construction opens and parses a few small files, and
// each Read() all but one. While it lives, the process's wait sampler
// samples at the pace of a phase. So a meter belongs where a phase is timed.
// It never runs on a device's thread or the render's hot path
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
class IoMeter {
 public:
  // Starts the sampling, and reads the counters: the phase's start.
  IoMeter();

  // Returns the figures from the meter's construction to now. It reads the
  // counters again. The blocked time comes from the same cgroup's file as
  // at the start.
  [[nodiscard]] IoFigures Read() const;

 private:
  // The counters at one instant.
  struct Sample {
    // The `some` total of the cgroup's io.pressure. None without PSI.
    std::optional<std::chrono::microseconds> stalled;
    // getrusage's ru_majflt: the major page faults since umbra started.
    MajorFaultCount major_faults;
    // getrusage's ru_inblock, the blocks read since then, of 512 bytes each.
    quantity::Bytes read_bytes{0};
    // getrusage's ru_oublock, the blocks written since then, of 512 bytes
    // each.
    quantity::Bytes written_bytes{0};
    // The bytes each NFS and SMB mount of the machine moved since it was
    // mounted.
    NetworkMountBytes network;
    // The time the process's wait sampler has caught. None without a
    // source.
    std::optional<SampledWaits> sampled;
  };

  // Reads the counters now. The stall total comes from the file at
  // `pressure_path`.
  [[nodiscard]] static Sample Take(const std::string& pressure_path);

  // Has the process's wait sampler sample while the meter lives. It is the
  // first member, so the sampling starts before the counters are read.
  WaitSampler::Span sampling_;
  // The cgroup's io.pressure file, found at construction. It is empty when
  // umbra's cgroup v2 is unknown.
  std::string pressure_path_;
  // The counters at construction.
  Sample start_;
};

}  // namespace umbra::base::machine

UMBRA_ASSUME_NONNULL_END
