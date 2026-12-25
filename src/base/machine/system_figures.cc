// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file reads the figures of the system. What they mean is in
// include/umbra/base/machine/system_figures.h.
//
// 1. At construction, the meter finds the directory of umbra's cgroup v2
//    (src/base/machine/cgroup.h). It takes a sample of the counters:
//    - getrusage's major faults;
//    - the `some` total of memory.pressure;
//    - the `max` count of memory.events;
//    - the `throttled_usec`, `nr_periods`, `nr_throttled` and `usage_usec` of
//      cpu.stat;
//    - the `some` total of cpu.pressure.
//    A file the meter cannot read counts 0, or none for the PSI, the periods
//    and the usage.
// 2. Read() takes a second sample and subtracts. Then it reads the limits
//    as they are:
//    - memory.max, a number of bytes or "max";
//    - cpu.max, "<quota> <period>" or "max <period>";
//    - the affinity's count of CPUs.

#include "umbra/base/machine/system_figures.h"

#include <sys/resource.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "cgroup.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/base/machine/machine_sample.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::machine {
namespace {

// Returns `end` − `start`, or 0 when the counter fell.
template <quantity::Numbered Tag>
quantity::Count<Tag> Growth(quantity::Count<Tag> start,
                            quantity::Count<Tag> end) {
  return end >= start ? end - start : quantity::Count<Tag>();
}

// Returns the page faults of umbra's threads that read from the disk, since
// umbra started. It returns 0 when they cannot be read.
MajorFaultCount MajorFaults() {
  // NOLINTNEXTLINE(misc-include-cleaner): <sys/resource.h> declares it.
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) != 0) {
    return {};
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access): glibc's ABI.
  const auto faults = usage.ru_majflt;
  return MajorFaultCount(faults < 0 ? 0 : static_cast<std::uint64_t>(faults));
}

// Returns `end` − `start`, or no time when the counter fell.
std::chrono::microseconds Growth(std::chrono::microseconds start,
                                 std::chrono::microseconds end) {
  return end >= start ? end - start : std::chrono::microseconds::zero();
}

// Returns the growth from `start` to `end`. None when either is.
std::optional<std::chrono::duration<double>> GrowthOf(
    std::optional<std::chrono::microseconds> start,
    std::optional<std::chrono::microseconds> end) {
  if (!start.has_value() || !end.has_value()) {
    return std::nullopt;
  }
  return Growth(*start, *end);
}

// Returns `count` µs, as the kernel's files count time. None without it.
std::optional<std::chrono::microseconds> Microseconds(
    std::optional<std::uint64_t> count) {
  if (!count.has_value()) {
    return std::nullopt;
  }
  return std::chrono::microseconds(*count);
}

// Returns the path of file `name` of the cgroup at `directory`. It returns
// empty when the directory is unknown.
std::string FileOf(const std::string& directory, std::string_view name) {
  return directory.empty() ? std::string()
                           : directory + "/" + std::string(name);
}

// Returns the memory limit in memory.max. It returns none for "max" or
// when the file cannot be read.
std::optional<quantity::Bytes> MemoryLimit(const std::string& directory) {
  return internal::FileText(FileOf(directory, "memory.max"))
      .and_then(ParseMemoryMax);
}

// Returns the cgroup's CPU limit, in CPUs, or none without one.
std::optional<double> CpuLimit(const std::string& directory) {
  return internal::FileText(FileOf(directory, "cpu.max")).and_then(ParseCpuMax);
}

}  // namespace

std::optional<QuotaPeriods> GrowthOf(const std::optional<QuotaPeriods>& start,
                                     const std::optional<QuotaPeriods>& end) {
  if (!start.has_value() || !end.has_value()) {
    return std::nullopt;
  }
  return QuotaPeriods{
      .passed = Growth(start->passed, end->passed),
      .throttled = Growth(start->throttled, end->throttled),
  };
}

quantity::Fraction ThrottledShare(const QuotaPeriods& span) {
  return quantity::ShareOf(span.throttled.Value(), span.passed.Value());
}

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
      .throttled = Growth(start_.throttled, end.throttled),
      .quota_periods = GrowthOf(start_.quota_periods, end.quota_periods),
      .cpus = CpuCount(internal::AffinityCpus()),
      .cpu_pressure = GrowthOf(start_.cpu_pressure, end.cpu_pressure),
      .cpu_usage = GrowthOf(start_.cpu_usage, end.cpu_usage),
  };
  figures.memory_stalled = GrowthOf(start_.memory_stalled, end.memory_stalled);
  return figures;
}

SystemMeter::Sample SystemMeter::Take(const std::string& directory) {
  return {
      .major_faults = MajorFaults(),
      .memory_stalled =
          internal::PsiSomeTotal(FileOf(directory, "memory.pressure")),
      .memory_limit_reached = MemoryLimitHitCount(
          internal::KeyedValue(FileOf(directory, "memory.events"), "max")
              .value_or(0)),
      .throttled =
          Microseconds(internal::KeyedValue(FileOf(directory, "cpu.stat"),
                                            "throttled_usec"))
              .value_or(std::chrono::microseconds::zero()),
      .quota_periods = internal::FileText(FileOf(directory, "cpu.stat"))
                           .and_then(ParseQuotaPeriods),
      .cpu_pressure = internal::PsiSomeTotal(FileOf(directory, "cpu.pressure")),
      .cpu_usage = Microseconds(
          internal::KeyedValue(FileOf(directory, "cpu.stat"), "usage_usec")),
  };
}

}  // namespace umbra::base::machine
