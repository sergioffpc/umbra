// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The worker's side of a distributed render: a process of umbra, `umbra
// worker`, that renders on its machine's devices for the coordinator of
// its cluster (docs/adr/0022-remote-devices-are-reached-over-tcp.md,
// docs/adr/0024-workers-find-their-coordinator-by-mdns.md). The run it
// takes part in is told in include/umbra/remote/workers.h.
//
// Once its two connections are open, a worker says who it is, then serves
// the coordinator's messages until the run ends. Each change set it
// receives, its devices commit, each on a host thread of its own, as the
// coordinator's devices commit theirs, so every device of the cluster
// holds the same render data by the same ids. A change set comes with its
// frame, and as soon as the coordinator has built it: the worker keeps it
// until its devices move to the first product of that frame, so that they
// render each product from the render data of its frame, and holds at most
// two frames, the one it renders and the next
// (docs/adr/0027-devices-run-one-frame-ahead.md). Each render product it
// receives, in order, its devices render, taking their batches from the
// blocks of passes the worker asks the coordinator for
// (include/umbra/remote/blocks.h);
// once the product has no pass left, it merges its devices' films in their
// order, as the coordinator would, and sends one film and one count. A
// worker neither denoises nor writes anything: the coordinator does, once,
// on the merge of every film.
//
// Asked for its film while a product renders, for a periodic checkpoint,
// the worker has its devices copy theirs between two batches and sends
// their merge, as its devices render on (include/umbra/remote/workers.h
// tells the exchange).
//
// A worker that is asked to stop leaves the run cleanly
// (docs/adr/0024-workers-find-their-coordinator-by-mdns.md):
//
// 1. It asks for no more blocks, and its devices take no more batches.
//    Each finishes the batch it holds, so the passes it rendered of the
//    product are the first passes of its blocks.
// 2. It merges its devices' films and sends one film and one count, as at
//    the end of a product, and the coordinator merges them.
// 3. Over its control connection, it says it leaves, returning the rest of
//    the blocks it holds, waits for the coordinator's answer, and closes.
//
// The coordinator hands the passes returned out again
// (include/umbra/remote/blocks.h), so none is lost and none renders
// twice.
//
// A worker that hears nothing from its coordinator for kSilence, or whose
// connections close before the run ends, holds the coordinator lost
// (include/umbra/remote/liveness.h): it drops the product it renders, and
// its service ends.
//
// A worker lives on from one coordinator to the next: when a run ends,
// however it ends, the caller destroys the devices, which frees their
// render data, and looks for the next coordinator, which may be the same
// one again, joining it as a new worker.

#ifndef UMBRA_REMOTE_WORKER_H_
#define UMBRA_REMOTE_WORKER_H_

#include <cstdint>
#include <functional>
#include <span>
#include <string_view>

#include "umbra/cluster/transport.h"
#include "umbra/core/safety.h"
#include "umbra/device/device.h"
#include "umbra/remote/liveness.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

// How a worker's service of a coordinator ended.
enum class ServiceEnd : std::uint8_t {
  // The coordinator ended its run.
  kRunEnded,
  // The connections closed or failed before the run ended, or the
  // coordinator fell silent for kSilence: the coordinator is gone.
  kCoordinatorLost,
  // The worker was asked to stop, and left the run cleanly.
  kLeft,
};

// Serves the coordinator at the other end of `link` with `devices`, which
// render the run, from `host`, the machine's name for the coordinator's
// messages, until the coordinator ends its run, its connections close, it
// is silent for kSilence of `clock`, or `should_stop` returns true, which
// it asks at least every 250 ms, and on
// which it leaves the run cleanly, as above: that waits for the batches
// its devices hold, and up to 2 s for the coordinator's answer. A
// heartbeat goes to the coordinator every second, from a thread of its own.
// A commit or a render that fails is reported to the coordinator, whose
// render stops with it. When it returns, the devices render nothing more,
// and `link`'s connections are closed.
[[nodiscard]] ServiceEnd Serve(cluster::Link& link,
                               std::span<device::Device* const> devices,
                               std::string_view host,
                               const std::function<bool()>& should_stop,
                               const Clock& clock = SteadyClock());

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_REMOTE_WORKER_H_
