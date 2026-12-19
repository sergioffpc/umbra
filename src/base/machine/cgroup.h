// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file finds and reads the files of umbra's cgroup v2. Two readers
// share it: the IO figures of a phase (include/umbra/base/machine/io_wait.h),
// and the system figures a run's hints read
// (include/umbra/base/machine/system_figures.h).
//
// A cgroup is a group of processes whose resources the kernel accounts and
// may limit together. A container is one. The cgroup's files lie under
// /sys/fs/cgroup. They hold:
// - its limits: memory.max, cpu.max;
// - its counters: memory.events, cpu.stat;
// - its pressure stall information, PSI: io.pressure, memory.pressure,
//   cpu.pressure.
// A PSI file's `some` line gives a total in µs. The total is the wall time
// during which at least one of the cgroup's tasks waited on that resource:
//
//   some avg10=0.00 avg60=0.00 avg300=0.00 total=756202
//   full avg10=0.00 avg60=0.00 avg300=0.00 total=736243
//
// A counter file holds one key and its value per line: "max 37",
// "throttled_usec 1204". Each read opens and parses one small file. So a
// read belongs where a phase or a frame is timed. It never runs on a
// device's thread or the render's hot path
// (docs/adr/0003-no-allocations-on-the-hot-path.md). Linux documents every
// file in Documentation/admin-guide/cgroup-v2.rst.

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
