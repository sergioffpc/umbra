// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Finds and reads the files in which Linux describes umbra's cgroup. This file
// owns what a cgroup is.
//
// Cgroups. Many programs share one machine, and one of them could take all the
// memory or all the processors. So Linux puts processes in groups. It counts
// what each group uses, and can set a limit on it. Such a group is a control
// group, or cgroup. The limit is on the group's sum: with a limit of 8 GiB, two
// processes of the group may use 4 GiB each, or one of them 7 and the other 1.
// A container is a cgroup, together with a view of the system of its own.
// Outside a container, a user's session is one.
//
// This matters to umbra because the machine may have 64 processors and 256 GiB,
// and umbra's cgroup be allowed 8 of them and 16 GiB. What holds umbra back is
// then the cgroup's limits, and its figures are the ones to read.
//
// The files. Linux shows the cgroups as directories under /sys/fs/cgroup, one
// per cgroup, and a cgroup's figures as small text files in its directory:
//
// - its limits: memory.max and cpu.max
//   (include/umbra/base/machine/system_figures.h explains them);
// - its counters: cpu.stat, memory.stat and memory.events;
// - the time its processes stood still for want of IO, memory or a processor:
//   io.pressure, memory.pressure and cpu.pressure. This is pressure stall
//   information, PSI (include/umbra/base/machine/io_wait.h).
//
// There are two versions of cgroups in Linux. umbra reads version 2. On a
// system with only version 1, the figures are absent.
//
// A counter file holds one key and its value per line: "max 37",
// "throttled_usec 1204". A pressure file holds two lines:
//
//   some avg10=0.00 avg60=0.00 avg300=0.00 total=756202
//   full avg10=0.00 avg60=0.00 avg300=0.00 total=736243
//
// `some` is about the time when at least one thread of the cgroup waited, and
// `full` about the time when all of them did. `total` is that time in µs. umbra
// reads the total of `some`.
//
// Each read opens and parses one small file. So a read belongs where a phase or
// a frame is timed, or on a thread of its own. It never runs on a device's
// thread or the render's hot path
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Other files of the module also read files of /proc through FileText().
//
// Source:
// - The Linux kernel documentation, "Control Group v2",
//   Documentation/admin-guide/cgroup-v2.rst; the format of every file.

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::machine::internal {

// Returns the decimal number `text` starts with, or none.
[[nodiscard]] std::optional<std::uint64_t> LeadingNumber(std::string_view text);

// Returns the directory of umbra's cgroup v2: "/sys/fs/cgroup/user.slice/...".
// It reads the line of /proc/self/cgroup with hierarchy 0 and no
// controllers: "0::/user.slice/...". It returns empty when the process has
// no such line, as on a system with only cgroup v1.
[[nodiscard]] std::string CgroupDirectory();

// Returns the text of the file at `path`, whole. It returns none when `path`
// is empty or the file cannot be read.
[[nodiscard]] std::optional<std::string> FileText(const std::string& path);

// Returns the total of the `some` line of the PSI file at `path`. It returns
// none when `path` is empty, or the file cannot be read or has no such line.
// The root cgroup has no PSI files. A kernel booted with psi=0 refuses the
// read.
[[nodiscard]] std::optional<std::chrono::microseconds> PsiSomeTotal(
    const std::string& path);

// Returns the value of `key` in the counter file at `path`. It returns none
// when `path` is empty, or the file cannot be read or has no such key.
[[nodiscard]] std::optional<std::uint64_t> KeyedValue(const std::string& path,
                                                      std::string_view key);

// Returns the CPUs umbra may run on, its affinity (sched_getaffinity), or 0
// when they cannot be read. A container's --cpuset-cpus narrows them.
[[nodiscard]] std::uint64_t AffinityCpus();

// Returns the first line of the file at `path`, without its newline. It
// returns none when `path` is empty or the file cannot be read.
[[nodiscard]] std::optional<std::string> FirstLine(const std::string& path);

}  // namespace umbra::base::machine::internal

UMBRA_ASSUME_NONNULL_END
