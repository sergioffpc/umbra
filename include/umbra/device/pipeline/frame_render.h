// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The frame pipeline: how a render node's devices render a frame. Each device
// runs on a host thread of its own, which lives for the whole render. The
// device commits the frame, then takes the frame's products in order. It
// moves to the next product as soon as it finds no pass left in its own. The
// devices that hold the last batches finish them meanwhile.
//
// The frames come one after another
// (docs/adr/0036-frames-render-one-after-another.md). The pipeline adds a
// frame only once the frame before is finished. So no device ever holds two
// frames.
//
// A product's sample passes come from a counter of its own
// (include/umbra/contract/pass/pass_counter.h). The blocks of passes that the
// coordinator node hands the render node feed the counter
// (include/umbra/contract/pass/product_passes.h). Each device takes batches
// from it until the feed ends. The batches of the last devices to return are
// the product's tail. If every device waited for the tail before it started the
// next product, each would sit idle for up to a batch. Here a device that
// finds the product's passes over moves on at once. So the tail of one
// product overlaps the start of the next:
//
//   cpu0  ── product 0 ──┐── product 1 ──┐── product 2 …
//   gpu0  ── product 0 ──────┐── product 1 ────┐── …
//                            └─ every device returned:
//                               product 0 is finished, on the host
//
// A render node's feed may have no pass at hand for now. The coordinator node
// may still hold some of the product's passes, out with another render node
// that may be lost. While another product's feed holds passes, the feed then
// gives the device nothing, and the device moves on. But the product is not
// over (contract::pass::PassCounter::IsOver). After the device has gone through
// every product, it goes back to those it left that are not over:
//
// - it renders the passes that they are given later;
// - it waits in the first of them while no feed holds any;
// - it leaves each product as the product ends.
//
// A product is finished only once every device has left it for good.
//
// Each device renders into a device film of its own for each product. So a
// device on product 1 writes nothing that a device still on product 0 reads.
// The device films go to the coordinator node as partial films, while they
// render and once more as the product is finished
// (contract::pass::PartialFilms).
//
// A device that fails halts the render:
//
// - the counter of every product not finished stops;
// - each device finishes the batch it renders;
// - no device commits a frame or starts a product that it has not already.
//
// A GPU that fails as it renders sits out the rest of the run instead
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md,
// Device::CanSitOut). It does so on four conditions:
//
// - its error is not "out of memory" (kResourceExhausted). A GPU short of
//   memory as it renders halts the render, as any device does;
// - its product's passes go back: its counter's feed takes back the
//   passes the device lost (PassCounter::CanTakeBack). On a render node,
//   they go back to the coordinator node, which hands them out again;
// - another device is left in the run. A device that ran out of memory at a
//   commit has left it;
// - the render is not halted.
//
// The device leaves the frame's products, and the other devices render on.
// It commits no later frame, and renders no pass of it. A GPU that fails
// with no device left halts the render, and its render node leaves.
//
// A CPU device reads the tiles of its textures from their files while it
// renders. So the process's wait sampler samples every 100 ms while the
// pipeline lives, on a thread of its own
// (include/umbra/base/machine/wait_sampler.h). The live progress then shows
// a render that waits on a FUSE mount.

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <thread>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/machine/wait_sampler.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/pass_counter.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/pipeline/device.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::pipeline {

// What one device's thread keeps of its render of one product, besides its
// film. Only that thread writes it. It is read once the product is finished.
struct DeviceRun {
  // The batches that the device rendered. The log counts the device's passes
  // and its waits for passes. It holds each batch when batches are traced.
  contract::pass::BatchLog batches;
  // The device's time rendering the product, between two reads of the clock
  // on its thread.
  std::chrono::steady_clock::duration time{};
};

// One product of the frame, as its devices render it: what each device's
// thread reads and writes. Everything that it views outlives the render.
struct ProductRender {
  // The product's frame parameters.
  const contract::product::FrameParameters* frame;
  // The counter that the devices take the product's passes from.
  contract::pass::PassCounter* passes;
  // One host film per device, in the devices' order. Each device hands its
  // device film to its host film.
  std::span<contract::film::HostFilm> films;
  // One run per device, in the devices' order.
  std::span<DeviceRun> runs;
};

// How the devices ended a product.
enum class ProductEnd : std::uint8_t {
  // No device started the product. The frame was halted before any device
  // reached it.
  kNotStarted,
  // Every device returned from the product with every pass of its feed
  // rendered.
  kRendered,
  // The product's counter stopped while it rendered, because a device failed
  // another product. The product holds fewer passes than it was handed.
  kStopped,
  // A device failed while it rendered the product.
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

  // Moves `device` to the frame: the device commits the frame's change set
  // to its render data. It is called once per device, on the device's
  // thread, before the device starts any of the frame's products. An error
  // halts the render, except kResourceExhausted. That error means the device
  // ran out of memory, at this commit or an earlier one. The device then
  // sits the frame out (src/render/frontend/session/frames_in_progress.h).
  // Commit is off the hot path, so it may allocate. By default it commits
  // nothing.
  [[nodiscard]] virtual std::expected<void, base::core::Error> Commit(
      Device& /*device*/) {
    return {};
  }

  // Tells that `device` sits the frame out without a commit. The device
  // failed as it rendered an earlier frame, and sits out the rest of the
  // run. It is called in place of Commit, on the device's thread. By
  // default it does nothing.
  virtual void SitsOut(Device& /*device*/) {}

  // Tells that `product` starts. It is called once, on the thread of the
  // first device to reach the product, before that device renders it. Every
  // other device that reaches the product waits for the call to return. It
  // is off the hot path, so it may allocate.
  virtual void Started(base::quantity::ProductIndex product) = 0;

  // Tells that the started `product` is the oldest product not finished. It
  // is called on the calling thread, in the products' order, once the
  // products before it are finished.
  virtual void Oldest(base::quantity::ProductIndex product) = 0;

  // Tells that every device has returned from `product`, or will never
  // start it. The product ended as `end`. The last device returned at
  // `returned`. It is called on the calling thread, once per product, in the
  // products' order, while the devices render the later products.
  virtual void Finished(base::quantity::ProductIndex product, ProductEnd end,
                        std::chrono::steady_clock::time_point returned) = 0;
};

// The frames of a render on its devices, one at a time. Each device moves
// through them on a host thread of its own:
//
// 1. It commits a frame.
// 2. It renders the frame's products in order. It moves to the next product
//    once the counter of its product hands it no pass.
// 3. It waits for the next frame.
//
// The calling thread adds each frame and finishes it. A device's first error
// halts the render, which stops the counter of every product in progress.
// A device that can sit out does so instead, as the file description says.
class FramePipeline {
 public:
  // Starts the threads of `devices`, which wait for the first frame. The
  // devices outlive the pipeline.
  explicit FramePipeline(
      std::span<Device* const> devices UMBRA_LIFETIME_CAPTURE_BY_THIS);
  FramePipeline(const FramePipeline&) = delete;
  FramePipeline& operator=(const FramePipeline&) = delete;
  FramePipeline(FramePipeline&&) = delete;
  FramePipeline& operator=(FramePipeline&&) = delete;
  // Halts the render, so no device starts what it has not started. It joins
  // every thread once each device has left the frame added, if any. A frame
  // not finished stays not finished.
  ~FramePipeline();

  // Adds the next frame, `products`. The frame tells `events` as each device
  // commits it, and as each product starts, becomes the oldest, and is
  // finished. The frame before must be finished. Adding a frame while
  // another is not finished ends the process with a fatal message, because
  // no device may hold two frames. A frame added once the render is halted
  // renders nothing. Everything that the frame views outlives its Finish.
  void Add(std::span<const ProductRender> products
               UMBRA_LIFETIME_CAPTURE_BY_THIS,
           ProductEvents& events UMBRA_LIFETIME_CAPTURE_BY_THIS);

  // Waits until every device has committed the frame added, or never will.
  // The change set that the devices read may change from then on. It returns
  // at once when no frame is added and not finished.
  void AwaitCommitted();

  // Finishes the frame added, on the calling thread. It tells the frame's
  // events as each product becomes the oldest, and as each is finished once
  // every device has left it. It fails in two cases:
  //
  // - a device has failed: the render is halted, and the frame is not whole.
  //   The error is the first device's error, in the devices' order, naming
  //   the device;
  // - no frame is left to finish: the error is kInternal.
  [[nodiscard]] std::expected<void, base::core::Error> Finish();

 private:
  // What the threads share. It is defined in the source.
  class Schedule;

  // Has the process's wait sampler sample at the render's pace while the
  // pipeline lives.
  base::machine::WaitSampler::Span sampling_{
      base::machine::ProcessWaitSampler(),
      base::machine::SamplingPace::kRender};
  // See Schedule. It is never null.
  std::unique_ptr<Schedule> schedule_;
  // Runs every device's thread. Once the pipeline is destroyed, it runs
  // until each device has left the frame added.
  std::jthread rendering_;
};

}  // namespace umbra::device::pipeline

UMBRA_ASSUME_NONNULL_END
