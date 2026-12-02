// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a render needs, besides a Device, of the device that drives the
// workers of a distributed render (include/umbra/remote/workers.h): room for
// each product on the workers, what each worker did, the passes they return
// unrendered and the bell rung as they come back, the rebuild of a device
// of this machine to the frame of those passes, and the halt that ends its
// waits once the render is halted
// (docs/adr/0022-remote-devices-are-reached-over-tcp.md,
// docs/adr/0027-devices-run-one-frame-ahead.md). See
// include/umbra/device/device.h for devices and frames, and
// include/umbra/device/pass_counter.h for the counter each product's
// passes are taken from.

#ifndef UMBRA_DEVICE_REMOTE_WORKERS_H_
#define UMBRA_DEVICE_REMOTE_WORKERS_H_

#include <cstdint>
#include <expected>
#include <vector>

#include "umbra/core/bell.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/device.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/worker_figures.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// What a render needs, besides a Device, of the device that drives the
// workers of a distributed render (include/umbra/remote/workers.h), which
// renders several products at once, each on a host thread of its own (see
// src/delegate/frame_render.h).
class RemoteWorkers {
 public:
  RemoteWorkers() = default;
  RemoteWorkers(const RemoteWorkers&) = delete;
  RemoteWorkers& operator=(const RemoteWorkers&) = delete;
  RemoteWorkers(RemoteWorkers&&) = delete;
  RemoteWorkers& operator=(RemoteWorkers&&) = delete;
  virtual ~RemoteWorkers() = default;

  // Called on the thread that drives the device, in the order of the
  // render, before its Render of the product whose counter is `passes`, of
  // frame `frame`, numbered from 0 in the order of the commits: waits until
  // the device has room for that product, as when a worker has no pass left
  // of the products it renders, or until every product it renders is
  // stopped. The device may have committed the next frame already.
  virtual void AwaitRoomFor(const PassCounter& passes, std::uint32_t frame) = 0;

  // What each worker did in the device's render of the product whose
  // counter is `passes`, in the order of their session ids, taken once that
  // Render has returned, so that the Renders running at once keep their
  // figures apart.
  [[nodiscard]] virtual std::vector<WorkerFigures> TakeRenderWorkers(
      const PassCounter& passes) = 0;

  // Whether passes of the product whose counter is `passes` came back from
  // a worker that left or failed, every pass of the counter taken, for a
  // device of this machine to render: a device that has left the product
  // must come back to it for them, since the workers render none of them
  // (docs/adr/0027-devices-run-one-frame-ahead.md). Callable from any
  // thread; it takes a lock, outside the hot path. The device rings
  // return_bell() once such passes have come back.
  [[nodiscard]] virtual bool HasReturnedPasses(const PassCounter& passes) = 0;

  // What a device of this machine that waits for its next frame waits on
  // (include/umbra/core/bell.h): the device rings it whenever passes come
  // back that HasReturnedPasses tells, so that the waiting device looks for
  // them then, and the render rings it whenever that device has something
  // else to look at, such as a frame added, so that one wait serves both.
  // Rung without a lock, so it may be rung holding any. It lasts as long
  // as the device.
  [[nodiscard]] virtual core::Bell& return_bell() = 0;

  // Rebuilds the render data of `device`, a device of this machine that
  // has committed frame `held`, numbered as AwaitRoomFor numbers it, to the
  // earlier frame of the product whose counter is `passes`, which no device
  // holds any more, so that it renders the passes returned to it: commits
  // the snapshot of that frame, with the removal of every prim the device
  // holds, on the calling thread, the device's. That frame stays the one a
  // snapshot holds until MoveForward. Fails when the device's commit fails,
  // or when that frame is no longer the oldest the device of remote
  // workers holds a snapshot of.
  [[nodiscard]] virtual std::expected<void, core::Error> RebuildTo(
      const PassCounter& passes, Device& device, std::uint32_t held) = 0;

  // Moves `device`, rebuilt by RebuildTo, forward again to frame `held`:
  // commits the change sets after the frame it was rebuilt to, up to
  // `held`, in order, on the calling thread, the device's. Fails when the
  // device's commit fails.
  [[nodiscard]] virtual std::expected<void, core::Error> MoveForward(
      Device& device, std::uint32_t held) = 0;

  // Called from any thread once the render is halted, as a run asked to
  // stop or a device that fails halts it (src/delegate/frame_render.h),
  // every counter of the products in progress stopped: ends every wait of
  // the device that no counter's stop ends, such as a commit's wait for a
  // worker, so that the render it halts can return. A halt is for the rest
  // of the render.
  virtual void Halt() = 0;
};

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_REMOTE_WORKERS_H_
