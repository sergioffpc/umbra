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
// 5. Read() takes a second sample from the same file and subtracts. A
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
#include "umbra/base/machine/network_mounts.h"

namespace umbra::base::machine {
namespace {

// The bytes of a block of ru_inblock and ru_oublock, whatever the device's
// own block size.
constexpr std::uint64_t kBlockBytes = 512;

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

std::string FormatIoFigures(const IoFigures& figures) {
  std::string line = std::format(
      "blocked on IO {}; {} major faults, {} read, {} written",
      figures.blocked.has_value() ? diagnostic::FormatDuration(*figures.blocked)
                                  : std::string("unknown"),
      diagnostic::FormatCount(figures.major_faults),
      diagnostic::FormatBytes(figures.read_bytes),
      diagnostic::FormatBytes(figures.written_bytes));
  if (figures.network_read_bytes.has_value() &&
      figures.network_written_bytes.has_value()) {
    line += std::format(
        "; {} read from network mounts, {} written to network mounts",
        diagnostic::FormatBytes(*figures.network_read_bytes),
        diagnostic::FormatBytes(*figures.network_written_bytes));
  }
  return line;
}

IoMeter::IoMeter()
    : pressure_path_(PressurePath()), start_(Take(pressure_path_)) {}

IoFigures IoMeter::Read() const {
  const Sample end = Take(pressure_path_);
  IoFigures figures{
      .blocked = std::nullopt,
      .major_faults = Growth(start_.major_faults, end.major_faults),
      .read_bytes = Growth(start_.read_blocks, end.read_blocks) * kBlockBytes,
      .written_bytes =
          Growth(start_.written_blocks, end.written_blocks) * kBlockBytes,
      .network_read_bytes = std::nullopt,
      .network_written_bytes = std::nullopt,
  };
  if (const auto network = NetworkGrowth(start_.network, end.network)) {
    figures.network_read_bytes = network->read.Value();
    figures.network_written_bytes = network->written.Value();
  }
  if (start_.stalled.has_value() && end.stalled.has_value()) {
    // A counter that fell gives no time.
    figures.blocked = std::max(*end.stalled - *start_.stalled,
                               std::chrono::microseconds::zero());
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
