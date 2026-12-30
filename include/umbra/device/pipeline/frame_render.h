// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The frame pipeline: how several devices render the frames of a run, with as
// little waiting as possible. This file owns the frame pipeline, and what it is
// for a device to sit out.
//
// A render node is the process of umbra that renders on a machine's devices.
// Each frame it renders has one or more render products, the image files. The
// devices share the sample passes of a product: each takes a batch of passes,
// renders it, and comes back for more (include/umbra/device/pipeline/device.h).
//
// The problem. The devices do not finish a product at the same moment. Say cpu1
// comes back for more passes and finds none, while cpu0 still has 60 ms of work
// left in its last batch. The time in which devices wait for the last batches
// is the product's tail (include/umbra/contract/pass/share_by_rate.h). If cpu1
// stood still, it would lose those 60 ms, and again some time at the end of
// every product.
//
// The solution. A device that finds no pass left goes on to the next product by
// itself. Here are two products, 0 and 1, on two devices equally fast. Each
// column is 10 ms, each digit is the product that a device works on, and a dot
// is a device that waits:
//
//   Every device waits for the last one:
//     cpu0  0000000000000000111111111111
//     cpu1  0000000000······111111111111
//
//   Each device goes on by itself:
//     cpu0  0000000000000000111111111
//     cpu1  0000000000111111111111111
//
// The work is the same, and it ends 30 ms sooner. The two products overlap in
// time without mixing. Each device has one device film per product. So cpu1,
// which renders product 1, writes nothing that cpu0 reads for product 0.
//
// Threads. Each device has a host thread that drives it, for as long as the
// pipeline lives (include/umbra/device/pipeline/device_threads.h). One more
// thread, the calling thread, adds the frames and finishes the products. A
// product is finished once every device has left it for good. The calling
// thread then says so, in the products' order, and the product's image can go
// on its way while the devices render the next products.
//
// One frame after another. Products overlap, and frames do not
// (docs/adr/0036-frames-render-one-after-another.md). The calling thread adds a
// frame only once the frame before is finished:
//
//   host  A                  F        F A
//   cpu0   CC0000000000000000111111111   CC00000000000000…
//   cpu1   CCCC00000000111111111111111   CCCC000000001111…
//
//   A  the calling thread adds a frame
//   C  the device commits the frame
//   F  the calling thread finishes a product
//
// So the tail of a frame's last product stays: cpu0 or cpu1 may wait there.
// That has a reason. Passes of a frame may come back to be rendered again, as
// the next paragraph says. A device that had gone on to the next frame would
// have changed its render data, and could not render them. No device ever holds
// the data of two frames.
//
// Going back to a product. A product's passes come from a counter of its own
// (include/umbra/contract/pass/image_tile_counter.h). On a render node, the
// coordinator node, the process that directs the render, hands out the passes
// in zones. A feed holds the zones for the counter
// (include/umbra/contract/pass/zone_feed.h). So a counter may have no pass for
// now, and get more later. For example:
//
// 1. The coordinator node gives the last passes of product 0 to another render
//    node. Here the feed of product 0 is empty, and the feed of product 1 holds
//    passes. The devices go on to product 1.
// 2. The other render node is lost, and its passes with it. The coordinator
//    node hands them out again, and some come here.
// 3. The devices go back to product 0 to render them.
//
// So a product that has no pass for now is not over
// (contract::pass::ImageTileCounter::IsOver). Once a device has gone through
// every product of the frame, it goes back to those it left that are not over:
//
// - it renders the passes that they have got since;
// - while none of them has a pass, it waits in the first;
// - it leaves each product for good once the product is over.
//
// When a device fails. Most failures halt the render. The counter of every
// product not finished stops, each device finishes the batch it is on, and no
// device starts another product or commits another frame.
//
// In two cases the device sits out instead: it renders nothing more in the run,
// and the other devices take its share.
//
// - It runs out of memory at a commit (kResourceExhausted). The scene is too
//   large for that device, and may fit the others.
// - It is a GPU, and it fails as it renders. The software below umbra, CUDA or
//   OptiX, may fail on one GPU while the others are well. A CPU device that
//   fails is a bug of umbra's, and halts the render (Device::CanSitOut,
//   docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
//
// A GPU that fails as it renders loses passes: those that it rendered into its
// own memory, and that the host does not have. Someone has to render them
// again, or the image would lack them. So the GPU sits out only when all of
// these hold, and halts the render otherwise:
//
// - its error is not "out of memory";
// - the feed of its product takes back the passes it lost
//   (ImageTileCounter::CanTakeBack). On a render node, they go back to the
//   coordinator node, which hands them out again;
// - another device renders the frame: it committed the frame, and is still in
//   the run. The GPU decides only once every device's commit of the frame is
//   counted, since a device still in its commit may yet run out of memory;
// - the render is not halted already.
//
// A device that sits out leaves every product of the frame. It commits no later
// frame, whether it ran out of memory at a commit or failed as it rendered.
// When the last device of a render node fails, the render halts there, and the
// render node leaves the run.
//
// Waits on files. A CPU device reads its textures from their files piece by
// piece, while it renders. When a file is on a server, that may be a long wait.
// So the pipeline has the process's wait sampler look for such waits, once
// every 100 ms, for as long as the pipeline lives
// (include/umbra/base/machine/wait_sampler.h). The live progress shows what it
// finds.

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
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/pipeline/device.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::pipeline {

// What one device's thread keeps of its render of one product, besides its
// film. Only that thread writes it. The host reads it once the product is
// finished.
struct DeviceRun {
  // The batches that the device rendered. The log counts the device's passes
  // and its waits for passes. It holds each batch when batches are traced.
  contract::pass::BatchLog batches;
  // How long the device's thread was in the render of the product, its waits
  // for passes included. A device that goes back to the product adds to it.
  std::chrono::steady_clock::duration time{};
};

// One product of the frame, as its devices render it: what each device's
// thread reads and writes. Everything that it views outlives the render.
struct ProductRender {
  // The product's frame parameters.
  const contract::product::FrameParameters* frame;
  // The counter that the devices take the product's passes from.
  contract::pass::ImageTileCounter* passes;
  // One host film per device, in the devices' order. Each device hands its
  // device film to its host film.
  std::span<contract::film::HostFilm> films;
  // One run per device, in the devices' order.
  std::span<DeviceRun> runs;
};

// How the devices ended a product.
enum class ProductEnd : std::uint8_t {
  // No device started the product. The frame was halted before any device
  // reached it, or every device sat the frame out.
  kNotStarted,
  // Every device returned from the product, and every pass that the product
  // was handed is rendered.
  kRendered,
  // The render halted while a device was still on the product, because a device
  // failed another product or its commit. The product's counter stopped, so
  // the product may hold fewer passes than it was handed.
  kStopped,
  // A device failed while it rendered the product.
  kFailed,
};

// What the pipeline tells its caller as a frame renders. The caller
// implements the members, and the pipeline calls them. For each product,
// Started comes first, then Oldest, then Finished. A product that no device
// starts gets Finished alone.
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
  // ran out of memory at this commit. The device then sits out the rest of
  // the run, and gets no later Commit. Commit is off the hot path, so it may
  // allocate. By default it commits nothing.
  [[nodiscard]] virtual std::expected<void, base::core::Error> Commit(
      Device& /*device*/) {
    return {};
  }

  // Hands `device` the frame's guiding field, through Device::Guide, or no
  // field. It is called once per device that committed the frame and renders
  // its products, on the device's thread, after the commit is counted and
  // before the device starts any product. So AwaitCommitted does not wait for
  // it, and a device that waits here for its field has taken no pass. A
  // call that waits returns once the render halts, or the pipeline's
  // destructor waits for it. Guide is off the hot path, so it may allocate. An
  // error halts the render, as a failed commit does: a learning phase that
  // fails ends the render node's run
  // (include/umbra/contract/pass/learning.h). By default it hands no field,
  // and the frame renders unguided.
  [[nodiscard]] virtual std::expected<void, base::core::Error> Guide(
      Device& /*device*/) {
    return {};
  }

  // Tells that the render halts: a device failed, or the pipeline closes.
  // A Guide that waits for its field returns once it hears it. It may be
  // called more than once, from any thread, while the frame is in the
  // pipeline. It must not wait. By default it does nothing.
  virtual void Halted() {}

  // Tells that `device` sits the frame out without a commit. The device ran
  // out of memory at the commit of an earlier frame, or failed as it
  // rendered one, and sits out the rest of the run. It is called in place of
  // Commit, on the device's thread. By default it does nothing.
  virtual void SitsOut(Device& /*device*/) {}

  // Tells that `product` starts. It is called once, on the thread of the
  // first device to reach the product, before that device renders it. Every
  // other device that reaches the product waits for the call to return. It
  // is off the hot path, so it may allocate.
  virtual void Started(base::quantity::ProductIndex product) = 0;

  // Tells that the started `product` is the oldest product not finished, so
  // it is the one whose progress to show. It is called on the calling thread,
  // in the products' order, once the products before it are finished.
  virtual void Oldest(base::quantity::ProductIndex product) = 0;

  // Tells that every device has left `product` for good, or will never
  // start it. The product ended as `end`. The last device left at
  // `returned`. It is called on the calling thread, once per product, in the
  // products' order, while the devices render the later products.
  virtual void Finished(base::quantity::ProductIndex product, ProductEnd end,
                        std::chrono::steady_clock::time_point returned) = 0;
};

// The frames of a render on its devices, one at a time. The calling thread
// does this for each frame:
//
// 1. Add hands the frame to the devices.
// 2. AwaitCommitted, if the caller needs it, waits until the change set may
//    change.
// 3. Finish waits for the devices, and finishes the products in order.
//
// Meanwhile, each device goes through the frame on a host thread of its own:
//
// 1. It commits the frame, and takes the frame's guiding field, if any.
// 2. It renders the frame's products in order. It goes on to the next product
//    once the counter of its product gives it no pass.
// 3. It goes back to the products that are not over.
// 4. It waits for the next frame.
//
// A device's error halts the render, or has the device sit out, as the file
// description says.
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

  // Adds the next frame, `products`, and returns at once. The frame tells
  // `events` as each device commits it, and as each product starts, becomes
  // the oldest, and is finished. A frame may have no product: the devices
  // still commit it, so that their render data stays up to date.
  //
  // The frame before must be finished. Adding a frame while another is not
  // finished ends the process with a fatal message, because no device may hold
  // two frames. A frame added once the render is halted renders nothing.
  // Everything that the frame views outlives its Finish.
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
