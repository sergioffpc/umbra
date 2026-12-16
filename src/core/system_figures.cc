// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file reads the figures of the system. What they mean is in
// include/umbra/core/system_figures.h.
//
// 1. At construction, the meter finds the directory of umbra's cgroup v2
//    (src/core/cgroup.h). It takes a sample of the counters:
//    - getrusage's major faults;
//    - the `some` total of memory.pressure;
//    - the `max` count of memory.events;
//    - the `throttled_usec` of cpu.stat.
//    A file the meter cannot read counts 0, or none for the PSI.
// 2. Read() takes a second sample and subtracts. Then it reads the limits
//    as they are:
//    - memory.max, a number of bytes or "max";
//    - cpu.max, "<quota> <period>" or "max <period>";
//    - the affinity's count of CPUs.
// 3. A file system is a network one when statfs's f_type is the magic
//    number of one of them. The numbers come from linux/magic.h and the
//    kernel's fs/smb.

#include "umbra/core/system_figures.h"

#include <sched.h>
#include <sys/resource.h>
#include <sys/statfs.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "cgroup.h"

namespace umbra::core {
namespace {

// Returns `end` − `start`, or 0 when the counter fell.
std::uint64_t Growth(std::uint64_t start, std::uint64_t end) {
  return end >= start ? end - start : 0;
}

// Returns the page faults of umbra's threads that read from the disk, since
// umbra started. It returns 0 when they cannot be read.
std::uint64_t MajorFaults() {
  // NOLINTNEXTLINE(misc-include-cleaner): <sys/resource.h> declares it.
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) != 0) {
    return 0;
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access): glibc's ABI.
  const auto faults = usage.ru_majflt;
  return faults < 0 ? 0 : static_cast<std::uint64_t>(faults);
}

// Returns the path of file `name` of the cgroup at `directory`. It returns
// empty when the directory is unknown.
std::string FileOf(const std::string& directory, std::string_view name) {
  return directory.empty() ? std::string()
                           : directory + "/" + std::string(name);
}

// Returns the memory limit in memory.max, in bytes. It returns none for
// "max" or when the file cannot be read.
std::optional<std::uint64_t> MemoryLimit(const std::string& directory) {
  const auto line = internal::FirstLine(FileOf(directory, "memory.max"));
  if (!line.has_value()) {
    return std::nullopt;
  }
  return internal::LeadingNumber(*line);
}

// Returns the CPU limit in cpu.max, in CPUs. It returns none for "max" or
// when the file cannot be read.
std::optional<double> CpuLimit(const std::string& directory) {
  const auto line = internal::FirstLine(FileOf(directory, "cpu.max"));
  if (!line.has_value()) {
    return std::nullopt;
  }
  const std::string_view text(*line);
  const auto quota = internal::LeadingNumber(text);
  const auto space = text.find(' ');
  if (!quota.has_value() || space == std::string_view::npos) {
    return std::nullopt;
  }
  const auto period = internal::LeadingNumber(text.substr(space + 1));
  if (!period.has_value() || *period == 0) {
    return std::nullopt;
  }
  return static_cast<double>(*quota) / static_cast<double>(*period);
}

// Returns the CPUs umbra may run on, or 0 when its affinity cannot be
// read.
std::uint64_t AffinityCpus() {
  // Value-initialization clears every CPU, as CPU_ZERO would.
  cpu_set_t set{};
  if (sched_getaffinity(0, sizeof(set), &set) != 0) {
    return 0;
  }
  const int count = CPU_COUNT(&set);
  return count < 0 ? 0 : static_cast<std::uint64_t>(count);
}

// A network file system: its statfs magic number, and its name.
struct NetworkFileSystem {
  // statfs's f_type for the file system.
  std::uint64_t magic = 0;
  // The file system's name, as a hint gives it.
  std::string_view name;
};

// The network file systems umbra recognizes.
constexpr std::array<NetworkFileSystem, 7> kNetworkFileSystems{
    {
        {.magic = 0x6969, .name = "nfs"},
        {.magic = 0xFF534D42, .name = "smb"},
        {.magic = 0xFE534D42, .name = "smb"},
        {.magic = 0x517B, .name = "smb"},
        {.magic = 0x00C36400, .name = "ceph"},
        {.magic = 0x0BD00BD0, .name = "lustre"},
        {.magic = 0x01021997, .name = "9p"},
    },
};

}  // namespace

SystemMeter::SystemMeter()
    : directory_(internal::CgroupDirectory()), start_(Take(directory_)) {}

SystemFigures SystemMeter::Read() const {
  const Sample end = Take(directory_);
  SystemFigures figures{
      .major_faults = Growth(start_.major_faults, end.major_faults),
      .memory_stalled = std::nullopt,
      .memory_limit = MemoryLimit(directory_),
      .memory_limit_reached =
          Growth(start_.memory_limit_reached, end.memory_limit_reached),
      .cpu_limit = CpuLimit(directory_),
      .throttled = std::chrono::microseconds(
          Growth(start_.throttled_us, end.throttled_us)),
      .cpus = AffinityCpus(),
  };
  if (start_.memory_stalled_us.has_value() &&
      end.memory_stalled_us.has_value()) {
    figures.memory_stalled = std::chrono::microseconds(
        Growth(*start_.memory_stalled_us, *end.memory_stalled_us));
  }
  return figures;
}

SystemMeter::Sample SystemMeter::Take(const std::string& directory) {
  return {
      .major_faults = MajorFaults(),
      .memory_stalled_us =
          internal::PsiSomeTotal(FileOf(directory, "memory.pressure")),
      .memory_limit_reached =
          internal::KeyedValue(FileOf(directory, "memory.events"), "max")
              .value_or(0),
      .throttled_us =
          internal::KeyedValue(FileOf(directory, "cpu.stat"), "throttled_usec")
              .value_or(0),
  };
}

std::string_view NetworkFileSystemOf(const std::string& path) {
  struct statfs file_system{};
  if (statfs(path.c_str(), &file_system) != 0) {
    return {};
  }
  const auto magic = static_cast<std::uint64_t>(file_system.f_type);
  for (const NetworkFileSystem& network : kNetworkFileSystems) {
    if (network.magic == magic) {
      return network.name;
    }
  }
  return {};
}

}  // namespace umbra::core
