// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a remote worker of a distributed render did in one phase, the commit
// or the render of one product, as the device that drives the workers
// (include/umbra/remote/workers.h) counts it, for the frame statistics
// (docs/adr/0023-phases-are-timed-and-reported.md).
//
// A worker's phase is two things that call for different remedies: the
// network, the bytes that crossed its two connections and the time they
// took, which a faster link shortens; and the worker's own work, the commit
// of its devices or their render, which faster or more devices shorten.
// The network figures are the difference of its connections' counters
// (include/umbra/cluster/connection.h) between the phase's start and end;
// the work is the worker's own measure, on its machine, which it sends with
// its answer: the committed message for a commit, its film for a render
// (src/remote/messages.h). Nothing is measured while a pass renders
// (docs/adr/0003-no-allocations-on-the-hot-path.md).

#ifndef UMBRA_DEVICE_WORKER_FIGURES_H_
#define UMBRA_DEVICE_WORKER_FIGURES_H_

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// One worker's part of a phase.
struct WorkerFigures {
  // Its machine's host name, as its join gives it ("render02").
  std::string name;
  // The names of its devices ("cpu0", "gpu0"), in the order it merges their
  // films.
  std::vector<std::string> devices;
  // The sample passes of the product its film averages; 0 for a commit.
  std::uint64_t passes = 0;
  // The bytes sent to it and received from it over its two connections
  // during the phase, the frames' headers included.
  std::uint64_t sent_bytes = 0;
  std::uint64_t received_bytes = 0;
  // The time those bytes took to cross: sending, and receiving from a
  // message's first byte to its last, not the wait for it to begin.
  std::chrono::nanoseconds network{0};
  // Its own work, on its machine: from the change set's arrival to the end
  // of its devices' commits, or from the product's start to its devices'
  // films.
  std::chrono::nanoseconds work{0};
};

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_WORKER_FIGURES_H_
