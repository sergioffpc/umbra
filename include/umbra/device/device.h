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
// the render vars to fill, one product after another, and one frame after
// another (docs/adr/0036-frames-render-one-after-another.md; see
// src/delegate/frame_render.h).
//
// The devices that render the same product take its sample passes, one
// sample of every pixel each, in batches from one shared counter, which
// balances the load without measuring anything (see
// include/umbra/device/pass_counter.h). Each device's film holds the
// running mean of the samples it rendered, and the devices' films are
// merged, each pixel weighted by its counts, into the mean of all the samples
// (see include/umbra/device/host_film.h): on a render node, into the
// partial films it sends its coordinator
// (include/umbra/device/product_passes.h).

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

// A device: what a render runs on, which renders from its own memory only.
// The render calls Commit, then Render for each render product of the
// frame, in order, then the same for the next frame, never two at once on
// one device; every device commits and renders on a host thread of its
// own at the same time, not always the same product.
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
  // when it runs out of memory as it commits them, which is no error of the
  // render: it may then hold a part of the frame's render data, which no
  // later change set can complete, so it sits out the rest of the run,
  // given no change set and no pass again
  // (docs/adr/0036-frames-render-one-after-another.md). It may drop what it
  // holds then, and the CPU device does; whatever it keeps goes as it is
  // destroyed. Fails with the cause when it cannot otherwise: the render then
  // stops.
  [[nodiscard]] virtual std::expected<void, core::Error> Commit(
      const ChangeSet& changes) = 0;

  // What its last commit did, as it counted it while it committed (see
  // include/umbra/device/commit_figures.h): read once Commit has returned,
  // never while it renders. Zeros by default, for a device that counts
  // nothing.
  [[nodiscard]] virtual CommitFigures last_commit() const;

  // Renders the render product `frame` describes, from what it committed:
  // takes batches of passes from `passes` until none is left and renders
  // each into its own film, as a running mean over the passes it renders,
  // then writes its film, each pixel's count included, and the ranges of
  // its passes into `film`, once after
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
