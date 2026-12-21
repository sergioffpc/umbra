// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The interface every device implements
// (docs/adr/0013-devices-render-from-their-own-memory.md). This file owns
// the theory of devices and frames. Other files hold the details:
// - include/umbra/contract/metric/device_kind.h: the kinds of device, and the
//   name each device goes by;
// - include/umbra/contract/product/frame_parameters.h: what a device renders
//   each render product with;
// - include/umbra/contract/pass/pass_counter.h: the sample passes a device
//   renders, and the counter it takes them from;
// - include/umbra/contract/film/host_film.h: the film a device hands the host.
//
// A device is what a render runs on: the cores of one NUMA node, or one GPU.
// Reading memory across sockets, or over the PCIe bus, is slower than
// reading local memory. A path tracer reads its geometry and textures at
// random, billions of times per frame. So every device renders as if it were a
// machine of its own. While it renders, its hot path reads only its own
// memory. That memory holds its own copy of the render data, built from what
// the commit gave it. A machine with two NUMA nodes and a GPU holds the
// render data three times, once in each device's memory.
//
// A render goes through two phases each frame:
// 1. The commit. The render delegate hands every device the change set: the
//    prims added, updated and removed since the last commit (see
//    include/umbra/contract/prim/change_set.h). Each device copies the change
//    set into its own memory. It builds or updates its render data from the
//    copy (see include/umbra/device/memory/accel_update.h).
// 2. The render. Each device renders the frame's render products in order.
//    For each product it receives the frame parameters: the shutter, the
//    camera, the image, the samples per pixel and the render vars to fill.
//
// Products render one after another, and frames one after another
// (docs/adr/0036-frames-render-one-after-another.md; see
// include/umbra/device/pipeline/frame_render.h).
//
// The devices that render a product share its sample passes. A sample pass
// is one sample of every pixel. The devices take the passes in batches from
// one shared counter. The counter balances the load without measuring
// anything (see include/umbra/contract/pass/pass_counter.h). Each device film
// holds the running mean of the samples its device rendered. The host merges
// the device films into the mean of all the samples, each pixel weighted by its
// counts (see include/umbra/contract/film/host_film.h). On a render node, the
// merge makes the partial films that the render node sends its coordinator node
// (include/umbra/contract/pass/product_passes.h).

#pragma once

#include <expected>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/device_kind.h"  // IWYU pragma: export
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/pass_counter.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/product/frame_parameters.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::pipeline {

// A device: what a render runs on. It renders from its own memory only.
// The render calls Commit, then Render for each render product of the
// frame, in order. Then it does the same for the next frame. It never makes
// two calls at once on one device. Every device commits and renders at the
// same time, on a host thread of its own. Two devices do not always render
// the same product at once.
class Device {
 public:
  Device() = default;
  Device(const Device&) = delete;
  Device& operator=(const Device&) = delete;
  Device(Device&&) = delete;
  Device& operator=(Device&&) = delete;
  virtual ~Device();

  // The device's name ("cpu0", "gpu0"), as DeviceName makes it (see
  // include/umbra/contract/metric/device_kind.h). Messages and logs name the
  // device by it. It never changes.
  [[nodiscard]] virtual std::string_view name() const UMBRA_LIFETIMEBOUND = 0;

  // Copies what `changes` gives into the device's own memory. Builds or
  // updates the render data from the copy, and drops what it built from the
  // prims removed. It reads `changes` only during the call.
  //
  // Fails with kResourceExhausted when the device runs out of memory as it
  // commits. That is no error of the render. The device may then hold a
  // part of the frame's render data, which no later change set can
  // complete. So the device sits out the rest of the run: it is given no
  // change set and no pass again
  // (docs/adr/0036-frames-render-one-after-another.md). The device may drop
  // what it holds then, and the CPU device does. Whatever it keeps goes when
  // it is destroyed.
  //
  // Fails with the cause on any other failure, and the render then stops.
  [[nodiscard]] virtual std::expected<void, base::core::Error> Commit(
      const contract::prim::ChangeSet& changes) = 0;

  // What the device's last commit did, as the device counted it while it
  // committed (see include/umbra/contract/metric/commit_figures.h). The caller
  // reads it once Commit has returned, never while the device renders. It is
  // zeros by default, for a device that counts nothing.
  [[nodiscard]] virtual contract::metric::CommitFigures last_commit() const;

  // Renders the render product that `frame` describes, from what the device
  // committed
  // (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md):
  // 1. It takes batches of passes from `passes` until none is left. Other
  //    devices take the other passes at the same time.
  // 2. It renders each batch into its device film, as a running mean over
  //    the passes it renders.
  // 3. It writes its film into `film`, each pixel's count included, with
  //    the ranges of its passes. It does so once after its last batch. It
  //    also does so after the batch it is rendering, whenever `frame`'s copy
  //    request asks.
  //
  // A device that takes no pass leaves `film` with none. When `batches`
  // records, each batch goes into it, as PassCounter::ForEachBatch records
  // it.
  //
  // Fails with the cause when the device cannot render. Before it fails, it
  // tells `passes` the passes it lost: those it took that no film in `film`
  // holds (PassCounter::Lose). The render then stops, unless the device
  // sits out (CanSitOut).
  [[nodiscard]] virtual std::expected<void, base::core::Error> Render(
      const contract::product::FrameParameters& frame,
      contract::pass::PassCounter& passes, contract::film::HostFilm& film,
      contract::pass::BatchLog& batches) = 0;

  // Whether the device sits out the rest of the run when its render fails
  // with an error other than "out of memory", while the other devices
  // render on
  // (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
  // A GPU does: CUDA or OptiX may fail on one GPU, and the others go on. A
  // CPU device that fails is a bug of umbra's, and stops the render. False
  // by default.
  [[nodiscard]] virtual bool CanSitOut() const { return false; }

  // The time the device waited for passes, over every product it rendered.
  // The render has each product's BatchLog add its waits to it
  // (BatchLog::CountWaitsIn).
  [[nodiscard]] base::machine::WaitClock& waits() UMBRA_LIFETIMEBOUND {
    return waits_;
  }

  // What the device says of itself now, for the live progress
  // (include/umbra/base/machine/live_devices.h): the time it waited, and what
  // HardwareFigures reads. Any thread calls it at any time, even while the
  // device renders.
  [[nodiscard]] base::machine::LiveFigures live() const;

 protected:
  // The device's memory and slowdown, as its hardware says them now. Any
  // thread calls it at any time. None by default, for a device that reads
  // nothing.
  [[nodiscard]] virtual base::machine::LiveFigures HardwareFigures() const;

 private:
  // See waits().
  base::machine::WaitClock waits_;
};

}  // namespace umbra::device::pipeline

UMBRA_ASSUME_NONNULL_END
