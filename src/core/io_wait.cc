// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a phase's IO figures are read. What they mean: see
// include/umbra/core/io_wait.h.
//
// 1. At construction the meter finds umbra's cgroup v2: the line of
//    /proc/self/cgroup whose hierarchy is 0 and whose controllers are none,
//    "0::/user.slice/...". Its path, under /sys/fs/cgroup, holds the
//    io.pressure file. A system with only cgroup v1 has no such line.
// 2. A sample reads that file and keeps the `total` of its `some` line:
//
//      some avg10=0.00 avg60=0.00 avg300=0.00 total=756202
//      full avg10=0.00 avg60=0.00 avg300=0.00 total=736243
//
//    The file is missing for the root cgroup and when the kernel has no
//    PSI, and reading it fails when PSI is disabled at boot (psi=0); then
//    the sample has no total.
// 3. It also reads getrusage(RUSAGE_SELF), whose ru_majflt, ru_inblock and
//    ru_oublock sum every thread of the process, living or joined.
// 4. Read() takes a second sample from the same file and subtracts. A
//    counter never falls, so a fall can only be a misread, and gives 0.

#include "umbra/core/io_wait.h"

#include <sys/resource.h>

#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

#include "umbra/core/number_format.h"

namespace umbra::core {
namespace {

// The bytes of a block of ru_inblock and ru_oublock, whatever the device's
// own block size.
constexpr std::uint64_t kBlockBytes = 512;

// Where the cgroup v2 hierarchy is mounted.
constexpr std::string_view kCgroupRoot = "/sys/fs/cgroup";

// The prefix of the cgroup v2 line of /proc/self/cgroup: hierarchy 0, no
// controllers.
constexpr std::string_view kUnifiedPrefix = "0::";

// The field of a PSI line that holds its total, in µs.
constexpr std::string_view kTotalField = "total=";

// The decimal number `text` starts with, or none.
std::optional<std::uint64_t> LeadingNumber(std::string_view text) {
  std::uint64_t value = 0;
  const char* const begin = std::to_address(text.begin());
  const auto [end, error] =
      std::from_chars(begin, std::to_address(text.end()), value);
  if (error != std::errc() || end == begin) {
    return std::nullopt;
  }
  return value;
}

// The io.pressure file of the cgroup v2 path in /proc/self/cgroup, or empty
// when the process has none.
std::string PressurePath() {
  std::ifstream file("/proc/self/cgroup");
  std::string line;
  while (std::getline(file, line)) {
    if (!line.starts_with(kUnifiedPrefix)) {
      continue;
    }
    std::string_view path(line);
    path.remove_prefix(kUnifiedPrefix.size());
    // "/" is the root of the hierarchy umbra sees: in a container's cgroup
    // namespace the container's own cgroup, whose io.pressure is there;
    // outside one the machine's root, which may have none, and then the
    // blocked time is absent.
    if (path == "/") {
      path = "";
    }
    return std::format("{}{}/io.pressure", kCgroupRoot, path);
  }
  return {};
}

// The total of the `some` line of the io.pressure file at `path`, in µs, or
// none when it cannot be read or has no such line.
std::optional<std::uint64_t> SomeTotal(const std::string& path) {
  if (path.empty()) {
    return std::nullopt;
  }
  std::ifstream file(path);
  std::string line;
  while (std::getline(file, line)) {
    if (!line.starts_with("some ")) {
      continue;
    }
    const std::size_t total = line.find(kTotalField);
    if (total == std::string::npos) {
      return std::nullopt;
    }
    return LeadingNumber(
        std::string_view(line).substr(total + kTotalField.size()));
  }
  return std::nullopt;
}

// `end` − `start`, or 0 when the counter fell.
std::uint64_t Growth(std::uint64_t start, std::uint64_t end) {
  return end >= start ? end - start : 0;
}

// A getrusage counter, which is never negative, as unsigned.
std::uint64_t NonNegative(std::int64_t count) {
  return count < 0 ? 0 : static_cast<std::uint64_t>(count);
}

}  // namespace

std::string FormatIoFigures(const IoFigures& figures) {
  return std::format(
      "blocked on IO {}; {} major faults, {} read, {} written",
      figures.blocked.has_value() ? FormatDuration(*figures.blocked)
                                  : std::string("unknown"),
      FormatCount(figures.major_faults), FormatBytes(figures.read_bytes),
      FormatBytes(figures.written_bytes));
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
  };
  if (start_.stalled_us.has_value() && end.stalled_us.has_value()) {
    figures.blocked =
        std::chrono::microseconds(Growth(*start_.stalled_us, *end.stalled_us));
  }
  return figures;
}

IoMeter::Sample IoMeter::Take(const std::string& pressure_path) {
  Sample sample{
      .stalled_us = SomeTotal(pressure_path),
      .major_faults = 0,
      .read_blocks = 0,
      .written_blocks = 0,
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

}  // namespace umbra::core
