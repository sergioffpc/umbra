// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The host's peak RSS, which each frame's figures keep, and its RSS now
// (include/umbra/contract/metric/frame_statistics.h). RSS, the resident set
// size, is the memory of a process held in RAM. The peak is the process's own,
// since the process started. So it is a property of umbra's work alone. Two
// runs of the same scene give it alike, unlike the machine's free memory
// (docs/adr/0023-phases-are-timed-and-reported.md).

#pragma once

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::metric {

// Returns the process's peak RSS since umbra started, from getrusage. Returns 0
// when the peak cannot be read.
[[nodiscard]] base::quantity::Bytes PeakRssBytes();

// Returns the process's RSS now, from /proc/self/statm. Returns 0 when it
// cannot be read. Unlike the peak, it compares with figures read at the same
// moment, such as the bytes the devices hold
// (include/umbra/contract/metric/frame_statistics.h, CommitStatistics).
[[nodiscard]] base::quantity::Bytes RssBytes();

}  // namespace umbra::contract::metric

UMBRA_ASSUME_NONNULL_END
