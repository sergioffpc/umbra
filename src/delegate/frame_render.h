// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node's devices render a frame: each device, on a host thread
// of its own that lives for the whole render, commits the frame, then
// takes its products in order, and moves to the next product as soon as it
// finds no pass left in its own, while the devices that hold the last
// batches finish them. The frames come one after another
// (docs/adr/0036-frames-render-one-after-another.md): a frame is added only
// once the one before is finished, so no device ever holds two frames.
//
// A product's sample passes come from a counter of its own (see
// include/umbra/device/pass_counter.h), fed by the blocks of passes the
// coordinator hands the render node (include/umbra/device/product_passes.h),
// and each device takes batches from it until the feed ends. The batches of
// the last devices to return are the product's tail: if every device waited
// for them before starting the next product, each would sit idle for up to
// a batch. Here a device that finds the product's passes over moves on at
// once, so the tail of one product overlaps the start of the next:
//
//   cpu0  ── product 0 ──┐── product 1 ──┐── product 2 …
//   gpu0  ── product 0 ──────┐── product 1 ────┐── …
//                            └─ every device returned:
//                               product 0 is finished, on the host
//
// A render node's feed may find no pass at hand for now while the
// coordinator still holds some of the product's passes, out with another
// render node that may be lost: the feed then gives the device nothing
// while another product's feed holds passes, and the device moves on, but
// the product is not over (device::PassCounter::IsOver). Once it has gone
// through every product, the device goes back to those it left that are
// not over, renders the passes they are given later, and waits in the
// first of them while no feed holds any; it leaves each as it ends. A
// product is finished only once every device has left it for good.
//
// Each device renders into a film of its own for each product, so a device
// on product 1 writes nothing a device still on product 0 reads; the
// devices' films go to the coordinator as partial films, as they render
// and once more as the product is finished (device::PartialFilms).
//
// A device that fails halts the render: the counter of every product not
// finished is stopped, each device finishes the batch it renders, and no
// device commits a frame or starts a product it has not.

#ifndef UMBRA_DELEGATE_FRAME_RENDER_H_
#define UMBRA_DELEGATE_FRAME_RENDER_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <thread>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/device.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_counter.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// What one device's thread keeps of its render of one product, besides its
// film: written by that thread only, and read once the product is finished.
struct DeviceRun {
  // The batches the device rendered, which count its passes and its waits
  // for passes, and hold each batch when they are traced.
  device::BatchLog batches;
  // Its time rendering the product, between two reads of the clock on its
  // thread.
  std::chrono::steady_clock::duration time{};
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
};

// How the devices ended a product.
enum class ProductEnd : std::uint8_t {
  // No device started it: the frame was halted before any reached it.
  kNotStarted,
  // Every device returned from it with every pass of its feed rendered.
  kRendered,
  // Its counter was stopped while it rendered: a device failed another
  // product. It holds fewer passes than it was handed.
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
  // render data. Called once per device, on its thread, before it starts
  // any of the frame's products; an error halts the render, but
  // kResourceExhausted, which has the device sit the frame out: it ran out
  // of memory, at this commit or an earlier one
  // (src/delegate/frames_in_progress.h). Out of the
  // hot path: it may allocate. Commits nothing by default.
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

// The frames of a render on its devices, one at a time, as each device
// moves through them on a host thread of its own: commits a frame, renders
// its products in order, moving to the next once the counter of its
// product hands it no pass, then waits for the next frame. The calling
// thread adds each frame and finishes it. A device's first error halts the
// render, which stops the counter of every product in progress.
class FramePipeline {
 public:
  // Starts the threads of `devices`, which wait for the first frame; they
  // outlive it.
  explicit FramePipeline(
      std::span<device::Device* const> devices UMBRA_LIFETIME_CAPTURE_BY_THIS);
  FramePipeline(const FramePipeline&) = delete;
  FramePipeline& operator=(const FramePipeline&) = delete;
  FramePipeline(FramePipeline&&) = delete;
  FramePipeline& operator=(FramePipeline&&) = delete;
  // Halts the render, so that no device starts what it has not, and joins
  // every thread once each device has left the frame added, if any; a
  // frame not finished stays so.
  ~FramePipeline();

  // Adds the next frame, `products`, which tells `events` as each device
  // commits it and each product starts, becomes the oldest and is
  // finished. The frame before must be finished: adding a frame while
  // another is not ends the process, with a fatal message, as no device
  // may hold two frames. A frame added once the render is halted renders
  // nothing. Everything it views outlives its Finish.
  void Add(std::span<const ProductRender> products
               UMBRA_LIFETIME_CAPTURE_BY_THIS,
           ProductEvents& events UMBRA_LIFETIME_CAPTURE_BY_THIS);

  // Waits until every device has committed the frame added, or never
  // will: the change set it read may change from then on. Returns at once
  // when no frame is added and not finished.
  void AwaitCommitted();

  // Finishes the frame added, on the calling thread: tells its events as
  // each product becomes the oldest and is finished, once every device has
  // left it. Fails with the first error of a device, in the devices' order,
  // naming it, once any has failed: the render is halted, and the frame not
  // whole. Fails with kInternal when no frame is left to finish.
  [[nodiscard]] std::expected<void, core::Error> Finish();

 private:
  // What the threads share; defined in the source.
  class Schedule;

  // See Schedule; never null.
  std::unique_ptr<Schedule> schedule_;
  // Runs every device's thread, until each has left the frame added once
  // the pipeline is destroyed.
  std::jthread rendering_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_FRAME_RENDER_H_
