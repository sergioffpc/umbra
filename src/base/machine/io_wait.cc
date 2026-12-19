// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file reads a phase's IO figures. What they mean is in
// include/umbra/base/machine/io_wait.h.
//
// 1. At construction, the meter finds the io.pressure file of umbra's
//    cgroup v2 (src/base/machine/cgroup.h). A system with only cgroup v1 has
//    none.
// 2. A sample reads the `total` of that file's `some` line. The file is
//    missing for the root cgroup and when the kernel has no PSI. Reading it
//    fails when PSI is disabled at boot (psi=0). Then the sample has no
//    total.
// 3. A sample also reads getrusage(RUSAGE_SELF). Its ru_majflt, ru_inblock
//    and ru_oublock sum every thread of the process, living or joined.
// 4. A sample also reads the byte counters of the machine's NFS and SMB
//    mounts (include/umbra/base/machine/network_mounts.h).
// 5. A sample also reads the time the process's wait sampler has caught
//    (include/umbra/base/machine/wait_sampler.h). The meter's span keeps the
//    sampler sampling from before the first sample to after the last.
// 6. Read() takes a second sample from the same file and subtracts. A
//    counter never falls. So a fall can only be a misread, and gives 0.

#include "umbra/base/machine/io_wait.h"

#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <optional>
#include <string>

#include "cgroup.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/machine/file_system.h"
#include "umbra/base/machine/network_mounts.h"
#include "umbra/base/machine/thread_wait.h"
#include "umbra/base/machine/wait_sampler.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.

namespace umbra::base::machine {
namespace {

// The size of a block of ru_inblock and ru_oublock, whatever the device's
// own block size.
constexpr quantity::Bytes kBlock(512);

// Returns the io.pressure file of umbra's cgroup, or empty when umbra has
// no cgroup v2.
std::string PressurePath() {
  const std::string directory = internal::CgroupDirectory();
  return directory.empty() ? std::string() : directory + "/io.pressure";
}

// Returns `end` − `start`, or 0 when the counter fell.
std::uint64_t Growth(std::uint64_t start, std::uint64_t end) {
  return end >= start ? end - start : 0;
}

// Returns a getrusage counter, which is never negative, as unsigned.
std::uint64_t NonNegative(std::int64_t count) {
  return count < 0 ? 0 : static_cast<std::uint64_t>(count);
}

}  // namespace

std::optional<std::chrono::duration<double>> SampledBlockedOn(
    const IoFigures& figures, const FileSystem& file_system) {
  switch (WaitResourceOf(file_system)) {
    case WaitResource::kDisk:
      return figures.sampled_disk_blocked;
    case WaitResource::kNetwork:
      return figures.sampled_network_blocked;
    case WaitResource::kNone:
      break;
  }
  return std::nullopt;
}

std::optional<std::chrono::duration<double>> BlockedOn(
    const IoFigures& figures, const FileSystem& file_system) {
  const std::optional<std::chrono::duration<double>> sampled =
      SampledBlockedOn(figures, file_system);
  if (!figures.blocked.has_value() || !sampled.has_value()) {
    return figures.blocked.has_value() ? figures.blocked : sampled;
  }
  return std::max(*figures.blocked, *sampled);
}

std::string FormatIoFigures(const IoFigures& figures) {
  std::string line = std::format(
      "blocked on IO {}; {} major faults, {} read, {} written",
      figures.blocked.has_value() ? diagnostic::FormatDuration(*figures.blocked)
                                  : std::string("unknown"),
      diagnostic::FormatCount(figures.major_faults), figures.read_bytes,
      figures.written_bytes);
  if (figures.network_read_bytes.has_value() &&
      figures.network_written_bytes.has_value()) {
    line += std::format(
        "; {} read from network mounts, {} written to network mounts",
        *figures.network_read_bytes, *figures.network_written_bytes);
  }
  return line;
}

IoMeter::IoMeter()
    : sampling_(ProcessWaitSampler(), SamplingPace::kPhase),
      pressure_path_(PressurePath()),
      start_(Take(pressure_path_)) {}

IoFigures IoMeter::Read() const {
  const Sample end = Take(pressure_path_);
  IoFigures figures{
      .blocked = std::nullopt,
      .major_faults = Growth(start_.major_faults, end.major_faults),
      .read_bytes = kBlock * Growth(start_.read_blocks, end.read_blocks),
      .written_bytes =
          kBlock * Growth(start_.written_blocks, end.written_blocks),
      .network_read_bytes = std::nullopt,
      .network_written_bytes = std::nullopt,
      .sampled_disk_blocked = std::nullopt,
      .sampled_network_blocked = std::nullopt,
  };
  if (const auto network = NetworkGrowth(start_.network, end.network)) {
    figures.network_read_bytes = network->read;
    figures.network_written_bytes = network->written;
  }
  if (start_.stalled.has_value() && end.stalled.has_value()) {
    // A counter that fell gives no time.
    figures.blocked = std::max(*end.stalled - *start_.stalled,
                               std::chrono::microseconds::zero());
  }
  if (start_.sampled.has_value() && end.sampled.has_value()) {
    figures.sampled_disk_blocked = std::max(
        end.sampled->disk - start_.sampled->disk, std::chrono::microseconds(0));
    figures.sampled_network_blocked =
        std::max(end.sampled->network - start_.sampled->network,
                 std::chrono::microseconds(0));
  }
  return figures;
}

IoMeter::Sample IoMeter::Take(const std::string& pressure_path) {
  Sample sample{
      // The kernel counts the stall in µs.
      .stalled = internal::PsiSomeTotal(pressure_path)
                     .transform([](std::uint64_t count) {
                       return std::chrono::microseconds(count);
                     }),
      .major_faults = 0,
      .read_blocks = 0,
      .written_blocks = 0,
      .network = ReadNetworkMounts(),
      .sampled = ProcessWaitSampler().Read(),
  };
  // NOLINTNEXTLINE(misc-include-cleaner): <sys/resource.h> declares it.
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) == 0) {
    // NOLINTBEGIN(cppcoreguidelines-pro-type-union-access): glibc's ABI.
    sample.major_faults = NonNegative(usage.ru_majflt);
    sample.read_blocks = NonNegative(usage.ru_inblock);
    sample.written_blocks = NonNegative(usage.ru_oublock);
    // NOLINTEND(cppcoreguidelines-pro-type-union-access)
  }
  return sample;
}

}  // namespace umbra::base::machine
