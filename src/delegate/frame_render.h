// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the devices render the products of a frame: each device takes the
// products in order and moves to the next one as soon as it finds no pass
// of its product left, while the devices that hold the product's last
// batches finish them (docs/adr/0027-devices-run-one-frame-ahead.md).
//
// A product's sample passes come from a counter of its own (see
// include/umbra/device/device.h), and each device takes batches from it
// until none is left. The batches of the last devices to return are the
// product's tail: if every device waited for them before starting the next
// product, each would sit idle for up to a batch, and a render with more
// devices than the product has passes would leave some devices with no pass
// at all. Here a device that finds the counter exhausted moves on at once,
// so the tail of one product overlaps the start of the next:
//
//   cpu0  ── product 0 ───────────┐── product 1 ─────────────── …
//   gpu0  ── product 0 ────────────────┐── product 1 ────────── …
//                                      └─ every device returned:
//                                         product 0 is merged, on the host
//
// Each device renders into a film of its own for each product, so a device
// on product 1 writes nothing a device still on product 0 reads. A product
// is finished, merged and denoised on the calling thread, in the products'
// order, once every device has returned from it, while the devices render
// the later ones; the image is the same as with every device on one product,
// up to the rounding of the merge, since pass s computes the same on any
// device and the merge weighs each film by its passes.
//
// A run asked to stop, or a device that fails, halts the frame: every
// product's counter is stopped, each device finishes the batch it renders,
// and no device starts a product it has not started.

#ifndef UMBRA_DELEGATE_FRAME_RENDER_H_
#define UMBRA_DELEGATE_FRAME_RENDER_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <vector>

#include "frame_progress.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/device/device.h"
#include "umbra/device/worker_figures.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// What one device's thread keeps of its render of one product, besides its
// film: written by that thread only, and read once the product is finished.
struct DeviceRun {
  // The batches the device rendered, when they are traced.
  device::BatchLog batches;
  // Its time rendering the product, between two reads of the clock on its
  // thread.
  std::chrono::steady_clock::duration time{};
  // The remote workers' parts of the product, when the device drives
  // workers (device::Device::last_render_workers), read on the device's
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

// Renders `products`, the frame's, on every device of `devices` at once,
// each on a host thread of its own that renders the products in order,
// moving to the next once the counter of its product hands it no pass;
// tells `events` as each product starts, becomes the oldest and is
// finished, the last two on the calling thread, which returns once every
// product is finished. With `control`, a host thread of its own polls it,
// and halts the frame once the run is asked to stop. Fails, once every
// device's thread is done, with the first error, in the devices' order,
// naming its device; the first error halts the frame.
[[nodiscard]] std::expected<void, core::Error> RenderProducts(
    std::span<device::Device* const> devices,
    std::span<const ProductRender> products,
    const RunControl* UMBRA_NULLABLE control, ProductEvents& events);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_FRAME_RENDER_H_
