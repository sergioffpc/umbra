// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file parses and reads the machine's counters. What they mean is in
// include/umbra/core/machine_sample.h.
//
// 1. At construction, the sampler finds umbra's cgroup v2
//    (src/core/cgroup.h), and the whole block devices: the entries of
//    /sys/block whose device does not lie under /sys/devices/virtual.
// 2. A sample reads /proc/diskstats, the cgroup's io.pressure,
//    /proc/self/mountstats and /proc/fs/cifs/Stats, and parses each. It
//    reads the cgroup's cpu.stat, cpu.max, cpu.pressure, memory.stat,
//    memory.max and memory.pressure, /proc/meminfo without a memory limit,
//    and umbra's affinity.
// 3. The parsers split the text into lines, and each line into fields
//    separated by spaces or tabs. A field that is not a number counts as
//    0, so a line of a newer kernel's format still parses.

#include "umbra/core/machine_sample.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "cgroup.h"
#include "umbra/core/quantity.h"

namespace umbra::core {
namespace {

// A sector of /proc/diskstats, whatever the device's own.
constexpr Bytes kSector{512};
// The fields of a /proc/diskstats line before its name, and the field of
// the sectors read and of the sectors written, counted from 0.
constexpr std::size_t kDiskName = 2;
constexpr std::size_t kSectorsRead = 5;
constexpr std::size_t kSectorsWritten = 9;
// The fields of a mountstats `bytes:` line that count the bytes read from
// and written to the server, counted from 0 after the label.
constexpr std::size_t kServerReadBytes = 4;
constexpr std::size_t kServerWrittenBytes = 5;
// The field of a mountstats per-op line that holds the execute time, in
// ms, counted from 0 after the label.
constexpr std::size_t kExecuteMs = 7;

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

// Whether `fields`, a line of mountstats, start a mount of an NFS file
// system: "device ... with fstype nfs" or "nfs4".
bool IsNfsMount(std::span<const std::string_view> fields) {
  const auto fstype = std::ranges::find(fields, "fstype");
  return fields.front() == "device" && fstype != fields.end() &&
         std::next(fstype) != fields.end() &&
         (*std::next(fstype) == "nfs" || *std::next(fstype) == "nfs4");
}

// Adds the counters of one line of an NFS mount's statistics to `nfs`.
void AddNfsLine(std::span<const std::string_view> fields, NfsCounters& nfs) {
  const std::string_view label = fields.front();
  const std::span<const std::string_view> values = fields.subspan(1);
  if (label == "bytes:") {
    nfs.read += Bytes(FieldOr0(values, kServerReadBytes));
    nfs.written += Bytes(FieldOr0(values, kServerWrittenBytes));
  } else if (label == "READ:" || label == "WRITE:") {
    nfs.execute_time += std::chrono::milliseconds(FieldOr0(values, kExecuteMs));
  }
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
// the machine has neither.
IoCounters NetworkMounts() {
  IoCounters counters;
  const std::optional<std::string> mountstats =
      internal::FileText("/proc/self/mountstats");
  const NfsCounters nfs =
      mountstats.has_value() ? ParseMountstats(*mountstats) : NfsCounters{};
  const std::optional<std::string> cifs =
      internal::FileText("/proc/fs/cifs/Stats");
  const SmbCounters smb =
      cifs.has_value() ? ParseCifsStats(*cifs) : SmbCounters{};
  if (nfs.mounts == 0 && smb.shares == 0) {
    return counters;
  }
  counters.in = nfs.read + smb.read;
  counters.out = nfs.written + smb.written;
  // SMB has no time waited. A machine whose only network mounts are SMB
  // shares has no time blocked.
  if (nfs.mounts > 0) {
    counters.blocked = nfs.execute_time;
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

NfsCounters ParseMountstats(std::string_view text) {
  NfsCounters nfs;
  // Whether the lines read belong to an NFS mount's statistics.
  enum class Mount : std::uint8_t { kOther, kNfs };
  Mount mount = Mount::kOther;
  ForEachLine(text, [&](std::string_view line) {
    const std::vector<std::string_view> fields = Fields(line);
    if (fields.empty()) {
      return;
    }
    if (fields.front() == "device") {
      mount = IsNfsMount(fields) ? Mount::kNfs : Mount::kOther;
      nfs.mounts += mount == Mount::kNfs ? 1 : 0;
      return;
    }
    if (mount == Mount::kNfs) {
      AddNfsLine(fields, nfs);
    }
  });
  return nfs;
}

SmbCounters ParseCifsStats(std::string_view text) {
  SmbCounters smb;
  // "Bytes read: 10  Bytes written: 20": the values are fields 2 and 5.
  constexpr std::size_t kRead = 2;
  constexpr std::size_t kWritten = 5;
  ForEachLine(text, [&](std::string_view line) {
    if (!line.starts_with("Bytes read:")) {
      return;
    }
    const std::vector<std::string_view> fields = Fields(line);
    ++smb.shares;
    smb.read += Bytes(FieldOr0(fields, kRead));
    smb.written += Bytes(FieldOr0(fields, kWritten));
  });
  return smb;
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

double UsableCpus(std::optional<double> quota, std::uint64_t affinity) {
  const auto cpus = static_cast<double>(affinity);
  return quota.has_value() ? std::min(*quota, cpus) : cpus;
}

std::optional<Bytes> ParseMemoryMax(std::string_view text) {
  const std::optional<std::uint64_t> limit = internal::LeadingNumber(text);
  return limit.has_value() ? std::optional(Bytes(*limit)) : std::nullopt;
}

std::optional<Bytes> ParseMemTotal(std::string_view text) {
  // "MemTotal:       32768000 kB": the size is in KiB, whatever the unit's
  // name says.
  const std::optional<std::uint64_t> kibibytes =
      ParseKeyedValue(text, "MemTotal:");
  return kibibytes.has_value() ? std::optional(kKiB * *kibibytes)
                               : std::nullopt;
}

std::optional<Bytes> ParseHeldMemory(std::string_view text) {
  const std::optional<std::uint64_t> anon = ParseKeyedValue(text, "anon");
  if (!anon.has_value()) {
    return std::nullopt;
  }
  return Bytes(*anon + ParseKeyedValue(text, "shmem").value_or(0));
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
    // The quota is what throttles. Without one, throttled_usec stays 0
    // and says nothing.
    if (quota.has_value()) {
      cpu.throttled = Microseconds(ParseKeyedValue(*stat, "throttled_usec"));
    }
  }
  if (const std::uint64_t affinity = internal::AffinityCpus(); affinity > 0) {
    cpu.cpus = UsableCpus(quota, affinity);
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

}  // namespace umbra::core
