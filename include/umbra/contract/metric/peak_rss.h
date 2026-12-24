// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How much memory umbra's process uses: the most it has ever held, and what it
// holds now. This file owns what the RSS and the peak RSS are.
//
// The problem. A user wants to know how much memory a scene needs, to choose a
// machine or the memory limit of a container. The free memory of the machine
// does not tell, since every other program changes it too. What umbra asks for
// does not tell either. Linux gives a program addresses at once, and gives a
// page of real memory only when the program first uses it
// (include/umbra/base/machine/memory_policy.h).
//
// The resident set size, RSS, counts what is really there: the pages of one
// process that are in RAM. It grows as the process uses memory, and falls as
// memory goes back. The peak RSS is the highest that the RSS has been since the
// process started:
//
//   RSS
//   8 GiB │       ██
//   6 GiB │    ██████   ███
//   4 GiB │  ██████████████
//   2 GiB │  ██████████████
//         └────────────────▶ time
//                 ▲       ▲
//                 │       └── now: RSS 6 GiB, peak RSS 8 GiB
//                 └── RSS 8 GiB, peak RSS 8 GiB
//
// The peak answers the user's question, because the machine has to hold the
// worst moment. It never falls. So the peak of a frame may come from an earlier
// frame. It depends on umbra's own work, so two runs of one scene give about
// the same (docs/adr/0023-phases-are-timed-and-reported.md).
//
// Each process has its own. The coordinator node and each render node are
// processes of their own, and report one peak each
// (include/umbra/coordinator/run/frame_report.h). The memory of a GPU is in
// neither figure.

#pragma once

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::metric {

// Returns the process's peak RSS since umbra started, from getrusage. Returns 0
// when the peak cannot be read.
[[nodiscard]] base::quantity::Bytes PeakRssBytes();

// Returns the process's RSS now, from /proc/self/statm. Returns 0 when it
// cannot be read. Unlike the peak, it can be compared with figures of the same
// moment, such as the bytes that the devices hold (CommitStatistics,
// include/umbra/contract/metric/frame_statistics.h).
[[nodiscard]] base::quantity::Bytes RssBytes();

}  // namespace umbra::contract::metric

UMBRA_ASSUME_NONNULL_END
