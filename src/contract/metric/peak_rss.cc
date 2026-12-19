// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Reads the peak RSS from getrusage(RUSAGE_SELF). Linux gives its
// ru_maxrss in KiB. What the peak RSS is: see
// include/umbra/contract/metric/peak_rss.h.

#include "umbra/contract/metric/peak_rss.h"

#include <sys/resource.h>

#include <cstdint>

namespace umbra::contract::metric {
namespace {

// The bytes of a KiB, ru_maxrss's unit on Linux.
constexpr std::uint64_t kKibi = 1024;

}  // namespace

std::uint64_t PeakRssBytes() {
  // NOLINTNEXTLINE(misc-include-cleaner): <sys/resource.h> declares it.
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) != 0) {
    return 0;
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access): glibc's ABI.
  const std::int64_t kibibytes = usage.ru_maxrss;
  return kibibytes < 0 ? 0 : static_cast<std::uint64_t>(kibibytes) * kKibi;
}

}  // namespace umbra::contract::metric
