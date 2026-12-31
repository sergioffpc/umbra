// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file parses and reads the machine's counters. What they mean is in
// include/umbra/base/machine/machine_sample.h.
//
// 1. At construction, the sampler finds umbra's cgroup v2
//    (src/base/machine/cgroup.h), and the whole block devices: the entries of
//    /sys/block whose device does not lie under /sys/devices/virtual.
// 2. A sample reads /proc/diskstats, the cgroup's io.pressure,
//    /proc/self/mountstats and /proc/fs/cifs/Stats, and parses each. It
//    reads the cgroup's cpu.stat, cpu.max, cpu.pressure, memory.stat,
//    memory.max and memory.pressure, /proc/meminfo without a memory limit,
//    and umbra's affinity. It takes the time the process's wait sampler
//    has caught, which costs no read.
// 3. The parsers split the text into lines, and each line into fields
//    separated by spaces or tabs. A field that is not a number counts as
//    0, so a line of a newer kernel's format still parses.

#include "umbra/base/machine/machine_sample.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "cgroup.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/base/machine/network_mounts.h"
#include "umbra/base/machine/system_figures.h"
#include "umbra/base/machine/wait_sampler.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::machine {
namespace {

// A sector of /proc/diskstats, whatever the device's own.
constexpr quantity::Bytes kSector{512};
// The fields of a /proc/diskstats line before its name, and the field of
// the sectors read and of the sectors written, counted from 0.
constexpr std::size_t kDiskName = 2;
constexpr std::size_t kSectorsRead = 5;
constexpr std::size_t kSectorsWritten = 9;

// The field of a PSI line that holds its total, in µs.
constexpr std::string_view kTotalField = "total=";

// Calls `visit` with each line of `text`, without its newline.
template <typename Visit>
void ForEachLine(std::string_view text, Visit visit) {
  while (!text.empty()) {
    const std::size_t end = text.find('\n');
    visit(text.substr(0, end));
    if (end == std::string_view::npos) {
      return;
    }
    text.remove_prefix(end + 1);
  }
}

// The fields of `line`, separated by spaces or tabs.
std::vector<std::string_view> Fields(std::string_view line) {
  std::vector<std::string_view> fields;
  constexpr std::string_view kBlanks = " \t";
  std::size_t start = line.find_first_not_of(kBlanks);
  while (start != std::string_view::npos) {
    const std::size_t end = line.find_first_of(kBlanks, start);
    fields.push_back(line.substr(start, end - start));
    start = line.find_first_not_of(kBlanks, end);
  }
  return fields;
}

// The number in `field`, or 0 when it holds none.
std::uint64_t NumberOr0(std::string_view field) {
  return internal::LeadingNumber(field).value_or(0);
}

// The number of field `field` of `fields`, counted from 0, or 0 when it is
// missing.
std::uint64_t FieldOr0(std::span<const std::string_view> fields,
                       std::size_t field) {
  return field < fields.size() ? NumberOr0(fields.subspan(field).front()) : 0;
}

// Returns the text of the file `name` of the cgroup at `directory`, or
// none without a cgroup or a file.
std::optional<std::string> CgroupText(const std::string& directory,
                                      std::string_view name) {
  if (directory.empty()) {
    return std::nullopt;
  }
  return internal::FileText(directory + "/" + std::string(name));
}

// Returns `count` µs, or none without it.
std::optional<std::chrono::microseconds> Microseconds(
    std::optional<std::uint64_t> count) {
  if (!count.has_value()) {
    return std::nullopt;
  }
  return std::chrono::microseconds(*count);
}

// Returns the names of the block devices of /sys/block that are not
// virtual: the machine's disks.
std::vector<std::string> WholeDevices() {
  std::vector<std::string> names;
  std::error_code error;
  for (const auto& entry :
       std::filesystem::directory_iterator("/sys/block", error)) {
    const std::filesystem::path target =
        std::filesystem::canonical(entry.path(), error);
    if (error || target.string().contains("/devices/virtual/")) {
      continue;
    }
    names.push_back(entry.path().filename().string());
  }
  return names;
}

// The counters of the network mounts, from NFS and SMB, or all absent when
// the machine has neither (include/umbra/base/machine/network_mounts.h).
IoCounters NetworkMounts() {
  IoCounters counters;
  const NetworkMountBytes mounts = ReadNetworkMounts();
  if (mounts.empty()) {
    return counters;
  }
  quantity::Bytes read{0};
  quantity::Bytes written{0};
  for (const MountBytes& bytes : std::views::values(mounts)) {
    read += bytes.read;
    written += bytes.written;
  }
  counters.in = read;
  counters.out = written;
  // SMB has no time waited. A machine whose only network mounts are SMB
  // shares has no time blocked.
  const std::optional<std::string> mountstats =
      internal::FileText("/proc/self/mountstats");
  if (mountstats.has_value()) {
    counters.blocked = ParseNfsExecuteTime(*mountstats);
  }
  return counters;
}

}  // namespace

BlockBytes ParseDiskstats(std::string_view text,
                          std::span<const std::string> whole_devices) {
  BlockBytes bytes;
  ForEachLine(text, [&](std::string_view line) {
    const std::vector<std::string_view> fields = Fields(line);
    if (fields.size() <= kSectorsWritten ||
        std::ranges::find(whole_devices, fields.at(kDiskName)) ==
            whole_devices.end()) {
      return;
    }
    bytes.read += kSector * FieldOr0(fields, kSectorsRead);
    bytes.written += kSector * FieldOr0(fields, kSectorsWritten);
  });
  return bytes;
}

std::optional<std::chrono::microseconds> ParsePsiSomeTotal(
    std::string_view text) {
  std::optional<std::chrono::microseconds> total;
  ForEachLine(text, [&](std::string_view line) {
    const std::size_t field = line.find(kTotalField);
    if (line.starts_with("some ") && field != std::string_view::npos) {
      const std::optional<std::uint64_t> number =
          internal::LeadingNumber(line.substr(field + kTotalField.size()));
      total = number.has_value()
                  ? std::optional(std::chrono::microseconds(*number))
                  : std::nullopt;
    }
  });
  return total;
}

std::optional<std::uint64_t> ParseKeyedValue(std::string_view text,
                                             std::string_view key) {
  std::optional<std::uint64_t> value;
  ForEachLine(text, [&](std::string_view line) {
    const std::vector<std::string_view> fields = Fields(line);
    if (!value.has_value() && fields.size() >= 2 && fields.front() == key) {
      value = internal::LeadingNumber(fields.at(1));
    }
  });
  return value;
}

std::optional<double> ParseCpuMax(std::string_view text) {
  const std::vector<std::string_view> fields =
      Fields(text.substr(0, text.find('\n')));
  if (fields.size() < 2) {
    return std::nullopt;
  }
  const std::optional<std::uint64_t> quota =
      internal::LeadingNumber(fields.front());
  const std::optional<std::uint64_t> period =
      internal::LeadingNumber(fields.at(1));
  if (!quota.has_value() || !period.has_value() || *period == 0) {
    return std::nullopt;
  }
  return static_cast<double>(*quota) / static_cast<double>(*period);
}

double UsableCpus(std::optional<double> quota, CpuCount affinity) {
  const auto cpus = static_cast<double>(affinity.Value());
  return quota.has_value() ? std::min(*quota, cpus) : cpus;
}

std::optional<quantity::Bytes> ParseMemoryMax(std::string_view text) {
  const std::optional<std::uint64_t> limit = internal::LeadingNumber(text);
  return limit.has_value() ? std::optional(quantity::Bytes(*limit))
                           : std::nullopt;
}

std::optional<QuotaPeriods> ParseQuotaPeriods(std::string_view text) {
  const std::optional<std::uint64_t> passed =
      ParseKeyedValue(text, "nr_periods");
  const std::optional<std::uint64_t> throttled =
      ParseKeyedValue(text, "nr_throttled");
  if (!passed.has_value() || !throttled.has_value()) {
    return std::nullopt;
  }
  return QuotaPeriods{
      .passed = QuotaPeriodCount(*passed),
      .throttled = QuotaPeriodCount(*throttled),
  };
}

std::optional<quantity::Bytes> ParseMemTotal(std::string_view text) {
  // "MemTotal:       32768000 kB": the size is in KiB, whatever the unit's
  // name says.
  const std::optional<std::uint64_t> kibibytes =
      ParseKeyedValue(text, "MemTotal:");
  return kibibytes.has_value() ? std::optional(quantity::kKiB * *kibibytes)
                               : std::nullopt;
}

std::optional<quantity::Bytes> ParseHeldMemory(std::string_view text) {
  const std::optional<std::uint64_t> anon = ParseKeyedValue(text, "anon");
  if (!anon.has_value()) {
    return std::nullopt;
  }
  return quantity::Bytes(*anon + ParseKeyedValue(text, "shmem").value_or(0));
}

MachineSampler::MachineSampler()
    : cgroup_(internal::CgroupDirectory()), whole_devices_(WholeDevices()) {}

MachineSample MachineSampler::Sample() const {
  MachineSample sample{
      .time = std::chrono::steady_clock::now(),
      .disk = {},
      .network_mounts = {},
      .cluster_link = {},
      .cpu = {},
      .memory = {},
      .devices = {},
      .host = {},
      .node_waits = {},
  };
  if (const auto diskstats = internal::FileText("/proc/diskstats");
      diskstats.has_value()) {
    const BlockBytes bytes = ParseDiskstats(*diskstats, whole_devices_);
    sample.disk.in = bytes.read;
    sample.disk.out = bytes.written;
  }
  if (const auto pressure = CgroupText(cgroup_, "io.pressure");
      pressure.has_value()) {
    sample.disk.blocked = ParsePsiSomeTotal(*pressure);
  }
  sample.network_mounts = NetworkMounts();
  if (const auto waits = ProcessWaitSampler().Read(); waits.has_value()) {
    sample.disk.sampled_blocked = waits->disk;
    sample.network_mounts.sampled_blocked = waits->network;
  }
  sample.cpu = Cpu();
  sample.memory = Memory();
  return sample;
}

CpuCounters MachineSampler::Cpu() const {
  CpuCounters cpu;
  const std::optional<double> quota =
      CgroupText(cgroup_, "cpu.max").and_then(ParseCpuMax);
  if (const auto stat = CgroupText(cgroup_, "cpu.stat"); stat.has_value()) {
    cpu.usage = Microseconds(ParseKeyedValue(*stat, "usage_usec"));
    // The quota is what throttles. Without one, its periods stay 0 and say
    // nothing.
    if (quota.has_value()) {
      cpu.quota_periods = ParseQuotaPeriods(*stat);
    }
  }
  if (const std::uint64_t affinity = internal::AffinityCpus(); affinity > 0) {
    cpu.cpus = UsableCpus(quota, CpuCount(affinity));
  }
  cpu.pressure =
      CgroupText(cgroup_, "cpu.pressure").and_then(ParsePsiSomeTotal);
  return cpu;
}

MemoryCounters MachineSampler::Memory() const {
  MemoryCounters memory;
  memory.held = CgroupText(cgroup_, "memory.stat").and_then(ParseHeldMemory);
  memory.limit = CgroupText(cgroup_, "memory.max").and_then(ParseMemoryMax);
  if (!memory.limit.has_value()) {
    memory.limit = internal::FileText("/proc/meminfo").and_then(ParseMemTotal);
  }
  memory.stalled =
      CgroupText(cgroup_, "memory.pressure").and_then(ParsePsiSomeTotal);
  return memory;
}

}  // namespace umbra::base::machine
