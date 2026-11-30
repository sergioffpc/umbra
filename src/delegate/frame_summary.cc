// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Writes the summary lines of a frame and of a render. What they look like:
// see src/delegate/frame_summary.h.
//
// 1. A frame's phases are summed over its products into PhaseSums; a
//    render's, over its frames, by Accumulate.
// 2. A line lists the sums in the order the phases run, each formatted by
//    core::FormatDuration; a render's divides each by its frames, for the
//    mean per frame.
// 3. The peak RSS comes from getrusage(RUSAGE_SELF), whose ru_maxrss Linux
//    gives in KiB.

#include "frame_summary.h"

#include <sys/resource.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <string>

#include "umbra/core/number_format.h"
#include "umbra/delegate/frame_statistics.h"

namespace umbra::delegate::internal {
namespace {

// The bytes of a KiB, ru_maxrss's unit on Linux.
constexpr std::uint64_t kKibi = 1024;

// "sync 2.31 s, commit 3.12 s, render 1 min 12 s, denoise 845 ms,
// write 96 ms": `sums`, each divided by `divisor`.
std::string PhaseList(const PhaseSums& sums, double divisor) {
  std::string list = std::format("sync {}, commit {}, render {}",
                                 core::FormatDuration(sums.sync / divisor),
                                 core::FormatDuration(sums.commit / divisor),
                                 core::FormatDuration(sums.render / divisor));
  if (sums.denoise.has_value()) {
    list += std::format(", denoise {}",
                        core::FormatDuration(*sums.denoise / divisor));
  }
  list += std::format(", write {}", core::FormatDuration(sums.write / divisor));
  return list;
}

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

PhaseSums SumsOf(const FrameStatistics& frame) {
  PhaseSums sums;
  sums.sync = frame.sync.time;
  sums.commit = frame.commit.time;
  for (const ProductStatistics& product : frame.products) {
    sums.render += product.render.time;
    sums.write += product.write.time;
    if (product.denoise.has_value()) {
      sums.denoise = sums.denoise.value_or(PhaseTime{}) + product.denoise->time;
    }
  }
  return sums;
}

void Accumulate(PhaseSums& sums, const PhaseSums& frame) {
  sums.sync += frame.sync;
  sums.commit += frame.commit;
  sums.render += frame.render;
  sums.write += frame.write;
  if (frame.denoise.has_value()) {
    sums.denoise = sums.denoise.value_or(PhaseTime{}) + *frame.denoise;
  }
}

std::string FrameSummary(const FrameStatistics& frame) {
  const std::string name = frame.frame.has_value()
                               ? std::format("Frame {}", *frame.frame)
                               : std::string("Frame default");
  return std::format(
      "{}: {} ({}), peak RSS {}", name, core::FormatDuration(frame.time),
      PhaseList(SumsOf(frame), 1.0), core::FormatBytes(frame.peak_rss_bytes));
}

std::string RenderSummary(std::size_t frames, PhaseTime total,
                          const LoadStatistics& load, const PhaseSums& sums,
                          std::uint64_t peak_rss_bytes) {
  return std::format(
      "Rendered {} frames in {} (load {}; per frame: {}), peak RSS {}",
      core::FormatCount(frames), core::FormatDuration(total),
      core::FormatDuration(load.time),
      PhaseList(sums, static_cast<double>(frames)),
      core::FormatBytes(peak_rss_bytes));
}

}  // namespace umbra::delegate::internal
