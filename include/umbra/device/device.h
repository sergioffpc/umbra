// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The interface every device implements, and the name each device goes by
// (docs/adr/0013-devices-render-from-their-own-memory.md). This file owns
// the theory of devices and frames. Other files hold the details:
// - include/umbra/device/frame_parameters.h: what a device renders each
//   render product with;
// - include/umbra/device/pass_counter.h: the sample passes a device renders,
//   and the counter it takes them from;
// - include/umbra/device/host_film.h: the film a device hands the host.
//
// A device is what a render runs on: the cores of one NUMA node, or one GPU.
// Reading memory across sockets, or over the PCIe bus, is slower than
// reading local memory. A path tracer reads its geometry and textures at
// random, billions of times a frame. So every device renders as if it were a
// machine of its own. While it renders, its hot path reads only its own
// memory. That memory holds its own copy of the render data, built from what
// the commit gave it. A machine with two NUMA nodes and a GPU holds the
// render data three times, once in each device's memory.
//
// A render goes through two phases each frame:
// 1. The commit. The render delegate hands every device the change set: the
//    prims added, updated and removed since the last commit (see
//    include/umbra/device/change_set.h). Each device copies the change set
//    into its own memory. It builds or updates its render data from the
//    copy (see include/umbra/device/accel_update.h).
// 2. The render. Each device renders the frame's render products in order.
//    For each product it receives the frame parameters: the shutter, the
//    camera, the image, the samples per pixel and the render vars to fill.
//
// Products render one after another, and frames one after another
// (docs/adr/0036-frames-render-one-after-another.md; see
// src/delegate/frame_render.h).
//
// The devices that render a product share its sample passes. A sample pass
// is one sample of every pixel. The devices take the passes in batches from
// one shared counter. The counter balances the load without measuring
// anything (see include/umbra/device/pass_counter.h). Each device film holds
// the running mean of the samples its device rendered. The host merges the
// device films into the mean of all the samples, each pixel weighted by its
// counts (see include/umbra/device/host_film.h). On a render node, the merge
// makes the partial films that the render node sends its coordinator
// (include/umbra/device/product_passes.h).

#pragma once

#include <cstdint>
#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/live_devices.h"
#include "umbra/core/safety.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/change_set.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_counter.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// What a device runs on. A device's name starts with its kind.
enum class DeviceKind : std::uint8_t {
  // A NUMA node's cores, rendering from that node's memory (see
  // include/umbra/core/cpu_topology.h).
  kCpu,
  // A GPU, rendering from its own memory.
  kGpu,
};

// The name of `kind`: "cpu" or "gpu". The names of its devices start with
// it, and the reports name the kind by it.
[[nodiscard]] constexpr std::string_view DeviceKindName(DeviceKind kind) {
  return kind == DeviceKind::kCpu ? "cpu" : "gpu";
}

// The name of a device. It is "cpu<index>" for the CPU device of NUMA node
// `index`, and "gpu<index>" for the device of the GPU of CUDA ordinal
// `index`.
[[nodiscard]] inline std::string DeviceName(DeviceKind kind, int index) {
  return std::format("{}{}", DeviceKindName(kind), index);
}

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

  // The device's name ("cpu0", "gpu0"), as DeviceName makes it. Messages
  // and logs name the device by it. It never changes.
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
  [[nodiscard]] virtual std::expected<void, core::Error> Commit(
      const ChangeSet& changes) = 0;

  // What the device's last commit did, as the device counted it while it
  // committed (see include/umbra/device/commit_figures.h). The caller reads
  // it once Commit has returned, never while the device renders. It is
  // zeros by default, for a device that counts nothing.
  [[nodiscard]] virtual CommitFigures last_commit() const;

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
  // it. Fails with the cause when the device cannot render, and the render
  // then stops.
  [[nodiscard]] virtual std::expected<void, core::Error> Render(
      const FrameParameters& frame, PassCounter& passes, HostFilm& film,
      BatchLog& batches) = 0;

  // The time the device waited for passes, over every product it rendered.
  // The render has each product's BatchLog add its waits to it
  // (BatchLog::CountWaitsIn).
  [[nodiscard]] core::WaitClock& waits() UMBRA_LIFETIMEBOUND { return waits_; }

  // What the device says of itself now, for the live progress
  // (include/umbra/core/live_devices.h): the time it waited, and what
  // HardwareFigures reads. Any thread calls it at any time, even while the
  // device renders.
  [[nodiscard]] core::LiveFigures live() const;

 protected:
  // The device's memory and slowdown, as its hardware says them now. Any
  // thread calls it at any time. None by default, for a device that reads
  // nothing.
  [[nodiscard]] virtual core::LiveFigures HardwareFigures() const;

 private:
  // See waits().
  core::WaitClock waits_;
};

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END
