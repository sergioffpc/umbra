// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The host's peak resident set size, which each frame's figures keep
// (include/umbra/render/frame_statistics.h): the process's own, since it
// started, a property of umbra's work alone, which two runs of the same
// scene give alike, unlike the free memory of the machine
// (docs/adr/0023-phases-are-timed-and-reported.md).

#ifndef UMBRA_RENDER_PEAK_RSS_H_
#define UMBRA_RENDER_PEAK_RSS_H_

#include <cstdint>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// The process's peak resident set size since umbra started, in bytes, from
// getrusage; 0 when it cannot be read.
[[nodiscard]] std::uint64_t PeakRssBytes();

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_RENDER_PEAK_RSS_H_
