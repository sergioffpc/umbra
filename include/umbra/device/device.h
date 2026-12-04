// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The interface every device implements
// (docs/adr/0013-devices-render-from-their-own-memory.md), and the name
// each device goes by. This file owns the theory of devices and frames; see
// include/umbra/device/frame_parameters.h for what a device renders each
// render product with, include/umbra/device/pass_counter.h for the sample
// passes it renders and the counter it takes them from, and
// include/umbra/device/host_film.h for the film it hands the host.
//
// A device is what a render runs on: the cores of one NUMA node, or one
// GPU. Reading memory across sockets, or over the PCIe bus, is slower than
// reading local memory, and a path tracer reads its geometry and textures
// at random, billions of times a frame. So every device
// renders as if it were a machine of its own: while it renders, its hot
// path reads only its own memory, its own copy of the render data, built
// from what it was given at the commit. A machine with two NUMA nodes and a
// GPU holds the render data three times, once in each device's memory.
//
// A render goes through two phases each frame. At the commit, the render
// delegate hands every device the change set, the prims added, updated and
// removed since the last commit (see include/umbra/device/change_set.h),
// and each device copies it into its own memory and builds or updates its
// render data (see include/umbra/device/accel_update.h). Then each device
// renders the frame's render products in order, given each product's frame
// parameters: the shutter, the camera, the image, the samples per pixel and
// the render vars to fill. A device that finds no pass of a product left
// moves to the next while the others finish theirs
// (docs/adr/0027-devices-run-one-frame-ahead.md; see
// src/delegate/frame_render.h).
//
// The devices that render the same product take its sample passes, one
// sample of every pixel each, in batches from one shared counter, which
// balances the load without measuring anything (see
// include/umbra/device/pass_counter.h). Each device's film holds the
// running mean of the samples it rendered, and the render pass merges the
// devices' films into the render buffers, the mean of all the samples (see
// include/umbra/device/host_film.h).

#ifndef UMBRA_DEVICE_DEVICE_H_
#define UMBRA_DEVICE_DEVICE_H_

#include <cstdint>
#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/change_set.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/worker_figures.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// What a device runs on, which its name starts with.
enum class DeviceKind : std::uint8_t {
  // A NUMA node's cores, rendering from that node's memory (see
  // include/umbra/core/cpu_topology.h).
  kCpu,
  // A GPU, rendering from its own memory.
  kGpu,
};

// The name of `kind` ("cpu", "gpu"), which its devices' names start with
// and the reports name it by.
[[nodiscard]] constexpr std::string_view DeviceKindName(DeviceKind kind) {
  return kind == DeviceKind::kCpu ? "cpu" : "gpu";
}

// The name of a device: "cpu<index>" for the CPU device of NUMA node
// `index`, "gpu<index>" for the device of the GPU of CUDA ordinal `index`.
[[nodiscard]] inline std::string DeviceName(DeviceKind kind, int index) {
  return std::format("{}{}", DeviceKindName(kind), index);
}

// What a render needs, besides a Device, of the device that drives the
// workers of a distributed render; see include/umbra/device/remote_workers.h.
class RemoteWorkers;

// A device: what a render runs on, which renders from its own memory only.
// The render calls Commit, then Render for each render product of the
// frame, in order, then the same for the next frame, never two at once on
// one device, but on the device of remote workers (RemoteWorkers), whose
// Renders of the products of up to two frames may run at once, each
// started, in order, once RemoteWorkers::AwaitRoomFor has returned for it,
// and whose Commit of the next frame may come before the products of the
// frame before have room; every device commits and renders on host threads
// of its own at the same time, not always the same product nor the same
// frame.
class Device {
 public:
  Device() = default;
  Device(const Device&) = delete;
  Device& operator=(const Device&) = delete;
  Device(Device&&) = delete;
  Device& operator=(Device&&) = delete;
  virtual ~Device();

  // Its name ("cpu0", "gpu0"), as DeviceName makes it; messages and logs
  // name the device by it. It never changes.
  [[nodiscard]] virtual std::string_view name() const UMBRA_LIFETIMEBOUND = 0;

  // Copies what `changes` gives into its own memory and builds or updates
  // its render data from it, dropping what it built from the prims removed.
  // It reads `changes` only during the call. Fails with kResourceExhausted
  // when the frame's render data does not fit its memory: it then sits the
  // frame out, rendering none of its products, which is no error, and
  // takes the next frame's change set as the change from this frame's, so
  // that it keeps the record of what `changes` gave, if not its render
  // data. Fails with the cause when it cannot otherwise: the render then
  // stops.
  [[nodiscard]] virtual std::expected<void, core::Error> Commit(
      const ChangeSet& changes) = 0;

  // What its last commit did, as it counted it while it committed (see
  // include/umbra/device/commit_figures.h): read once Commit has returned,
  // never while it renders. Zeros by default, for a device that counts
  // nothing.
  [[nodiscard]] virtual CommitFigures last_commit() const;

  // What each remote worker it drives did in its last commit, in the order
  // of their session ids (see
  // include/umbra/device/worker_figures.h): read once Commit has returned,
  // never while it runs. Empty by default, for a device of this machine.
  [[nodiscard]] virtual std::vector<WorkerFigures> last_commit_workers() const;

  // The remote workers it drives, when it stands for those of a distributed
  // render, which has it render several products at once; null by default,
  // for a device of this machine. It never changes, and is cheap.
  [[nodiscard]] virtual RemoteWorkers* UMBRA_NULLABLE remote_workers();

  // Whether the figures it gives, of its commit (last_commit) and of its
  // part of a product, are those of work it did itself: true by default,
  // for a device of this machine. False for a device that stands for the
  // remote workers of a distributed render, as Workers does, which gives
  // their figures apart, one per worker (last_commit_workers; see
  // include/umbra/device/worker_figures.h). The session and the render pass
  // ask as they keep each device's figures (see IsListedByName in
  // src/delegate/device_lines.h). It never changes, and is cheap.
  [[nodiscard]] virtual bool HasOwnFigures() const;

  // Whether it answers a copy request (CopyRequest, in
  // include/umbra/device/host_film.h), copying its film to the host between
  // two batches when one is raised: true by default, for a device that
  // hands its film off through a FilmHandOff, and for Workers, which
  // answers a checkpoint's request with its workers' films so far
  // (include/umbra/remote/workers.h). False for a device that has no film
  // to copy. The render pass asks as a product starts: a checkpoint waits
  // for the copy of each device that answers, once it has begun the
  // product, and for no other (see DeviceWait in
  // src/delegate/frame_progress.h). It never changes, and is cheap.
  [[nodiscard]] virtual bool CanCopyOnRequest() const;

  // Renders the render product `frame` describes, from what it committed:
  // takes batches of passes from `passes` until none is left and renders
  // each into its own film, as a running mean over the passes it renders,
  // then writes its film and its count of passes into `film`, once after
  // its last batch and, whenever `frame`'s copy request asks, after the
  // batch it is rendering
  // (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).
  // Other devices take the other passes at the same time. A device that
  // takes no pass leaves `film` with none. Each batch it renders goes into
  // `batches`, when it records, as PassCounter::ForEachBatch records it.
  // Fails with the cause when it cannot: the render then stops.
  [[nodiscard]] virtual std::expected<void, core::Error> Render(
      const FrameParameters& frame, PassCounter& passes, HostFilm& film,
      BatchLog& batches) = 0;
};

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_DEVICE_H_
