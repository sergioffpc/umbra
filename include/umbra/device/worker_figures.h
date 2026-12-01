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
// its film (src/remote/messages.h). A commit waits for no answer, as a
// worker commits a frame's change set only once its devices move to the
// frame (docs/adr/0027-devices-run-one-frame-ahead.md): its figures are
// those of the send, with no work, and the worker's commit counts in the
// work of the product it moved to. Nothing is measured while a pass renders
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Over TCP the figures also hold what the run's hints read of the link
// (docs/adr/0025-a-run-ends-with-measured-hints.md): the segments sent to
// the worker and sent again, from the same counters, and how far this
// machine's kernel lets the data connection's buffers grow against the
// size umbra wants for them.

#ifndef UMBRA_DEVICE_WORKER_FIGURES_H_
#define UMBRA_DEVICE_WORKER_FIGURES_H_

#include <chrono>
#include <cstdint>
#include <optional>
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
  // Its own work, on its machine, from the product's start to its devices'
  // films, the commits of the frame it moved to included; 0 for a commit.
  std::chrono::nanoseconds work{0};
  // Each of its devices' time rendering the product's batches, in the order
  // of `devices`, on its machine: the time `work` holds less the waits for
  // blocks of passes, and those of a device that has none left while
  // another renders the last. Empty for a commit.
  std::vector<std::chrono::nanoseconds> rendering;
  // The TCP segments the coordinator sent it over its connections during
  // the phase, those sent again included; 0 over a transport in memory.
  std::uint64_t segments_sent = 0;
  // Of those, the segments sent again (include/umbra/cluster/connection.h
  // says what that tells).
  std::uint64_t segments_retransmitted = 0;
  // The size the coordinator wants for each buffer of its data connection,
  // the bandwidth-delay product it sizes them for, in bytes.
  std::uint64_t buffer_wanted = 0;
  // The largest the coordinator's machine lets that connection's send
  // buffer grow, in bytes; none over a transport in memory, or when the
  // kernel's limits cannot be read.
  std::optional<std::uint64_t> send_buffer_ceiling;
  // The largest it lets its receive buffer grow, likewise.
  std::optional<std::uint64_t> receive_buffer_ceiling;
};

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_WORKER_FIGURES_H_
