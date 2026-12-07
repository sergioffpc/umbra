// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra finds and reads the files of its cgroup v2, which the IO
// figures of a phase (include/umbra/core/io_wait.h) and the figures of the
// system a run's hints read (include/umbra/core/system_figures.h) share.
//
// A cgroup is a group of processes whose resources the kernel accounts and
// may limit together; a container is one. Its files, under /sys/fs/cgroup,
// hold its limits (memory.max, cpu.max), its counters (memory.events,
// cpu.stat) and its pressure stall information, PSI (io.pressure,
// memory.pressure, cpu.pressure): the wall time during which at least one
// of its tasks waited on that resource, the `some` line's total, in µs:
//
//   some avg10=0.00 avg60=0.00 avg300=0.00 total=756202
//   full avg10=0.00 avg60=0.00 avg300=0.00 total=736243
//
// A counter file holds one key and its value per line ("max 37",
// "throttled_usec 1204"). Each read opens and parses one small file, so a
// read belongs where a phase or a frame is timed, never on a device's
// thread or the render's hot path
// (docs/adr/0003-no-allocations-on-the-hot-path.md). Linux documents every
// file in Documentation/admin-guide/cgroup-v2.rst.

#ifndef UMBRA_CORE_CGROUP_H_
#define UMBRA_CORE_CGROUP_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core::internal {

// The decimal number `text` starts with, or none.
[[nodiscard]] std::optional<std::uint64_t> LeadingNumber(std::string_view text);

// The directory of umbra's cgroup v2 ("/sys/fs/cgroup/user.slice/..."), from
// the line of /proc/self/cgroup whose hierarchy is 0 and whose controllers
// are none ("0::/user.slice/..."); empty when the process has none, as on a
// system with only cgroup v1.
[[nodiscard]] std::string CgroupDirectory();

// The total of the `some` line of the PSI file at `path`, in µs; none when
// `path` is empty, or the file cannot be read or has no such line: the
// root cgroup has none, and a kernel booted with psi=0 refuses the read.
[[nodiscard]] std::optional<std::uint64_t> PsiSomeTotal(
    const std::string& path);

// The value of `key` in the counter file at `path`; none when `path` is
// empty, or the file cannot be read or has no such key.
[[nodiscard]] std::optional<std::uint64_t> KeyedValue(const std::string& path,
                                                      std::string_view key);

// The first line of the file at `path`, without its newline; none when
// `path` is empty or the file cannot be read.
[[nodiscard]] std::optional<std::string> FirstLine(const std::string& path);

}  // namespace umbra::core::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CORE_CGROUP_H_
