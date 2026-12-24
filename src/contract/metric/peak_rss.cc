// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Reads the peak RSS and the RSS of umbra's process from the kernel.
// include/umbra/contract/metric/peak_rss.h explains both.
//
// 1. The peak RSS comes from getrusage(RUSAGE_SELF), whose ru_maxrss is in KiB
//    on Linux.
// 2. The RSS comes from /proc/self/statm, a line of numbers of pages. The
//    second number is the pages in RAM. Times the size of a page, it gives the
//    bytes.

#include "umbra/contract/metric/peak_rss.h"

#include <sys/resource.h>
#include <unistd.h>

#include <cstdint>
#include <fstream>

#include "umbra/base/quantity/quantity.h"

namespace umbra::contract::metric {

base::quantity::Bytes PeakRssBytes() {
  // NOLINTNEXTLINE(misc-include-cleaner): <sys/resource.h> declares it.
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) != 0) {
    return {};
  }
  // ru_maxrss counts KiB on Linux.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access): glibc's ABI.
  const std::int64_t kibibytes = usage.ru_maxrss;
  return base::quantity::kKiB *
         (kibibytes < 0 ? 0 : static_cast<std::uint64_t>(kibibytes));
}

base::quantity::Bytes RssBytes() {
  std::ifstream statm("/proc/self/statm");
  std::uint64_t size = 0;
  std::uint64_t resident = 0;
  statm >> size >> resident;
  const std::int64_t page = sysconf(_SC_PAGESIZE);
  if (!statm || page <= 0) {
    return {};
  }
  return base::quantity::Bytes(resident) * static_cast<std::uint64_t>(page);
}

}  // namespace umbra::contract::metric
