// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the devices render the frames of a render: each device takes the
// products of a frame in order and moves to the next product, then to the
// next frame, as soon as it finds no pass left in its own, while the
// devices that hold the last batches finish them
// (docs/adr/0027-devices-run-one-frame-ahead.md).
//
// A product's sample passes come from a counter of its own (see
// include/umbra/device/device.h), and each device takes batches from it
// until none is left. The batches of the last devices to return are the
// product's tail: if every device waited for them before starting the next
// product, each would sit idle for up to a batch, and a render with more
// devices than the product has passes would leave some devices with no pass
// at all. Here a device that finds the counter exhausted moves on at once,
// so the tail of one product overlaps the start of the next, and the tail
// of a frame the start of the next frame:
//
//   cpu0  ── frame 0, product 0 ──┐── frame 0, product 1 ──┐── frame 1 …
//   gpu0  ── frame 0, product 0 ──────┐── frame 0, product 1 ────┐── …
//                                     └─ every device returned:
//                                        product 0 is merged, on the host
//
// Each device renders into a film of its own for each product, so a device
// on product 1 writes nothing a device still on product 0 reads. A device
// that moves to a frame first commits it: it applies the frame's change set
// to its own render data, on its own host thread, while the devices still
// on the frame before render from theirs (see src/delegate/commit.h). The
// host adds a frame once it has synced it, and adds frame N+2 only once
// frame N is finished, so a device runs at most one frame ahead. A product
// is finished, merged and denoised on the host, the products and the
// frames in their order, once every device has returned from it, while the
// devices render the later ones; the image is the same as with every device
// on one product, up to the rounding of the merge, since pass s computes the
// same on any device and the merge weighs each film by its passes.
//
// A run asked to stop, or a device that fails, halts the render: the
// counter of every product not finished, of every frame, is stopped, each
// device finishes the batch it renders, and no device commits a frame or
// starts a product it has not.
//
// The workers of a distributed render are one device of the render that
// renders several products at once (device::RemoteWorkers): each
// worker moves to the next product, and to the next frame, on its own,
// while others still render the product before. That device renders each
// product on a host thread of its own, started in order once the device
// has room for it, and commits each frame on a host thread of its own as
// soon as the frame is added, while the products of the frame before may
// still wait for room: a distributed render's coordinator sends the next
// frame's change set as soon as it is built.
//
// A worker that leaves, or fails, returns the passes it did not render
// (include/umbra/remote/returned_passes.h), maybe after every device of this
// machine has left their product. Such a device comes back for them: before
// each product it starts, and while it waits for the next frame, it looks
// at the products it has left, of its frame and of the one before, and
// renders the passes returned to one into a film of its own, which it then
// combines with its first film of the product, as one film of both their
// passes. A device that holds a later frame than the product's, when no
// other device of this machine still holds the product's, has its render
// data rebuilt to that frame first, from the snapshot the workers' device
// keeps of it, and moved forward again after
// (device::RemoteWorkers::RebuildTo): so a returned pass is always
// rendered, and from the frame's own scene.

#ifndef UMBRA_DELEGATE_FRAME_RENDER_H_
#define UMBRA_DELEGATE_FRAME_RENDER_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <thread>
#include <vector>

#include "frame_progress.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/device/device.h"
#include "umbra/device/worker_figures.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// The frames in progress at most: the oldest not finished, and the one after
// it, which the devices that have left the oldest render.
inline constexpr std::size_t kFramesInProgress = 2;

// What one device's thread keeps of its render of one product, besides its
// film: written by that thread only, and read once the product is finished.
struct DeviceRun {
  // The batches the device rendered, when they are traced.
  device::BatchLog batches;
  // Its time rendering the product, between two reads of the clock on its
  // thread.
  std::chrono::steady_clock::duration time{};
  // The remote workers' parts of the product, when the device drives
  // workers (device::RemoteWorkers::TakeRenderWorkers), taken on the device's
  // thread as its render returns: by the time the product is finished the
  // device may render the next one.
  std::vector<device::WorkerFigures> workers;
};

// One product of the frame, as its devices render it: what each device's
// thread reads and writes. Everything it views outlives the render.
struct ProductRender {
  // The product's frame parameters.
  const device::FrameParameters* frame;
  // The counter the devices take the product's passes from.
  device::PassCounter* passes;
  // One host film per device, in the devices' order, which the device
  // hands its film to.
  std::span<device::HostFilm> films;
  // One run per device, in their order.
  std::span<DeviceRun> runs;
  // One watch per device, in their order, which a checkpoint reads.
  std::span<DeviceWatch> watches;
};

// How the devices ended a product.
enum class ProductEnd : std::uint8_t {
  // No device started it: the frame was halted before any reached it.
  kNotStarted,
  // Every device returned from it with every pass taken, or with passes no
  // device would take, its counter not stopped before every pass was
  // taken.
  kRendered,
  // Its counter was stopped while it rendered: the run was asked to stop,
  // or a device failed another product. It holds fewer passes than it asks
  // for.
  kStopped,
  // A device failed rendering it.
  kFailed,
};

// What the render of a frame's products tells its caller as it goes.
class ProductEvents {
 public:
  ProductEvents() = default;
  ProductEvents(const ProductEvents&) = delete;
  ProductEvents& operator=(const ProductEvents&) = delete;
  ProductEvents(ProductEvents&&) = delete;
  ProductEvents& operator=(ProductEvents&&) = delete;
  virtual ~ProductEvents() = default;

  // `device` moves to the frame: it commits the frame's change set to its
  // render data. Called once per device that reaches the frame, on its
  // thread, before it starts any of the frame's products; an error halts
  // the render. Out of the hot path: it may allocate. Commits nothing by
  // default.
  [[nodiscard]] virtual std::expected<void, core::Error> Commit(
      device::Device& /*device*/) {
    return {};
  }

  // The `index`th product starts: called once, on the thread of the first
  // device to reach it, before that device renders it, while every other
  // device that reaches it waits for the call to return. Out of the hot
  // path: it may allocate.
  virtual void Started(std::size_t index) = 0;

  // The `index`th product, started, is the oldest product not finished:
  // called on the calling thread, in the products' order, once the
  // products before it are finished.
  virtual void Oldest(std::size_t index) = 0;

  // Every device has returned from the `index`th product, or will never
  // start it, which ended as `end`; the last device returned at `returned`.
  // Called on the calling thread, once per product, in their order, while
  // the devices render the later products.
  virtual void Finished(std::size_t index, ProductEnd end,
                        std::chrono::steady_clock::time_point returned) = 0;
};

// The frames of a render on its devices, as each device moves through them
// on a host thread of its own: commits a frame, renders its products in
// order, moving to the next once the counter of its product hands it no
// pass, then moves to the next frame added. The calling thread adds the
// frames and finishes them, in order. With a run control, a host thread of
// its own polls it, and halts the render once the run is asked to stop. A
// device's first error halts it too.
class FramePipeline {
 public:
  // Starts the threads of `devices`, and of `control`, if any, which wait
  // for the first frame; both outlive it.
  FramePipeline(
      std::span<device::Device* const> devices UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const RunControl* UMBRA_NULLABLE control UMBRA_LIFETIME_CAPTURE_BY_THIS);
  FramePipeline(const FramePipeline&) = delete;
  FramePipeline& operator=(const FramePipeline&) = delete;
  FramePipeline(FramePipeline&&) = delete;
  FramePipeline& operator=(FramePipeline&&) = delete;
  // Halts the render, so that no device starts what it has not, and joins
  // every thread once each device has left every frame added; the frames
  // not finished stay so.
  ~FramePipeline();

  // Adds the next frame, `products`, which tells `events` as each device
  // commits it and each product starts, becomes the oldest and is
  // finished: the devices move to it once they find no pass left in the
  // frame before. At most one frame added is not finished yet, so that no
  // device runs more than one frame ahead: adding another ends the process,
  // with a fatal message. A frame added once the render is
  // halted renders nothing. Everything it views outlives its FinishOldest.
  void Add(std::span<const ProductRender> products
               UMBRA_LIFETIME_CAPTURE_BY_THIS,
           ProductEvents& events UMBRA_LIFETIME_CAPTURE_BY_THIS);

  // Waits until every device has committed the last frame added, or never
  // will: the change set it read may change from then on.
  void AwaitCommitted();

  // Finishes the oldest frame added not finished, on the calling thread:
  // tells its events as each product becomes the oldest and is finished,
  // once every device has left it. Fails with the first error of a device,
  // in the devices' order, naming it, once any has failed: the render is
  // halted, and the frame not whole.
  [[nodiscard]] std::expected<void, core::Error> FinishOldest();

 private:
  // What the threads share; defined in the source.
  class Schedule;

  // Halts `schedule` once `control` asks the run to stop, polling it every
  // 20 ms until `stop` is requested.
  static void WatchStop(const std::stop_token& stop, const RunControl& control,
                        Schedule& schedule);

  // See Schedule; never null.
  std::unique_ptr<Schedule> schedule_;
  // Runs every device's thread, until each has left every frame added once
  // the pipeline is destroyed.
  std::jthread rendering_;
  // Polls the run control, if any.
  std::optional<std::jthread> stop_watch_;
};

// Renders `products`, the frame's, on every device of `devices` at once,
// as the only frame of a FramePipeline: tells `events` as each product
// starts, becomes the oldest and is finished, the last two on the calling
// thread, which returns once every product is finished. Fails as
// FramePipeline::FinishOldest does.
[[nodiscard]] std::expected<void, core::Error> RenderProducts(
    std::span<device::Device* const> devices,
    std::span<const ProductRender> products,
    const RunControl* UMBRA_NULLABLE control, ProductEvents& events);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_FRAME_RENDER_H_
