// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a device is, and the interface that every device implements
// (docs/adr/0013-devices-render-from-their-own-memory.md). This file owns what
// a device is.
//
// What renders. A machine has several parts that can compute an image: its
// processors, and its GPUs. Each part that umbra hands work to is a device.
// There are two kinds, and a run uses one of them
// (docs/adr/0004-render-devices.md):
//
// - A CPU device is the cores of one NUMA node: a group of cores with memory
//   wired straight to them (include/umbra/base/machine/cpu_topology.h).
// - A GPU device is one GPU. A GPU is a processor of its own, with thousands of
//   threads and its own memory. The PCIe bus joins it to the rest of the
//   machine.
//
// The problem. A renderer spends most of its time reading memory. It follows
// rays of light through the scene, and each ray reads the scene at places that
// nobody can guess beforehand. That is billions of reads per frame. A device
// reads its own memory fast. It reads another part's memory slowly, because the
// data crosses the link between NUMA nodes, or the PCIe bus. With one copy of
// the scene for the whole machine, all devices but one would pay that price on
// nearly every read.
//
// The solution. Every device renders as if it were a machine of its own. It
// holds its own copy of the render data, which is what it renders from: the
// shapes, the materials, the lights, and the structures that find what a ray
// meets. A render on two NUMA nodes holds the render data twice, and a render
// on a GPU holds it once:
//
//          cpu0                  cpu1                  gpu0
//   ┌────────────────┐    ┌────────────────┐    ┌────────────────┐
//   │     cores      │    │     cores      │    │  GPU threads   │
//   │       ↕        │    │       ↕        │    │       ↕        │
//   │  render data   │    │  render data   │    │  render data   │
//   │  device film   │    │  device film   │    │  device film   │
//   └────────────────┘    └────────────────┘    └────────────────┘
//     node 0's memory       node 1's memory       the GPU's memory
//
// The copies cost memory, and save the slow reads. On its hot path, the code
// that repeats for every sample (include/umbra/base/core/single_source.h), a
// device reads only its own memory. The device film is where the device keeps
// the image that it computes (include/umbra/contract/film/host_film.h).
//
// Before the first frame. A device may have programs to compile before it can
// render at all. A GPU does: OptiX, NVIDIA's library that traces rays on a
// GPU, compiles umbra's programs for that GPU and its driver. That takes
// seconds, unless OptiX finds the result of an earlier run in its disk cache
// (src/device/gpu/README.md, "Compiling the programs"). The render node has its
// devices compile before it says that it is ready, so that the time of a
// render holds none of it (CompilePrograms).
//
// What a device does for each frame. A frame is one moment of the scene, such
// as one image of an animation. Rendering it takes two phases:
//
// 1. The commit brings the device's copy up to date. The host is the part of
//    umbra that runs outside the devices. It gives every device the same change
//    set: the prims, or objects of the scene, that were added, updated or
//    removed since the last commit (include/umbra/contract/prim/change_set.h).
//    The device copies what the change set holds into its own memory. Then it
//    builds or updates its render data from that copy
//    (include/umbra/device/memory/accel_update.h).
// 2. The render computes the frame's render products, one after another. A
//    render product is one image file
//    (include/umbra/contract/product/render_vars.h). For each one, the device
//    gets the frame parameters. They say when the shutter is open, which camera
//    looks, how large the image is, how many samples each pixel takes, and
//    which quantities to write
//    (include/umbra/contract/product/frame_parameters.h).
//
// Between the two, a device may get the frame's guiding field: where light
// comes from in each part of the scene, which the bounces of its paths follow
// (include/umbra/render/backend/integrator/guided_bsdf.h). The field is a part
// of what the device holds for the frame. It copies it into its own memory, and
// it stays fixed while the frame renders.
//
// How devices share a product. A pixel's color is the mean of many samples. A
// sample pass is one sample of every pixel. The devices split the passes, not
// the image. Each device takes a few passes, a batch, from a counter that they
// all share. It renders them, then comes back for more. A device twice as fast
// comes back twice as often, so the work balances by itself
// (include/umbra/contract/pass/image_tile_counter.h).
//
// Each device film holds the mean of the samples that its device rendered. The
// host then merges the device films into one image, and weighs each pixel by
// its number of samples. Say gpu1 rendered 1 pass, and its value of a pixel is
// 4. gpu0 rendered 3 passes, and the mean of their values is 0. The merged
// value is the mean of all 4 samples (include/umbra/contract/film/host_film.h):
//
//   (1·4 + 3·0) / 4 = 1
//
// On a render node, the merged films are the partial films that it sends to its
// coordinator node (include/umbra/contract/pass/product_passes.h).
//
// Who implements a device. Each kind of device has a device backend: the code
// that traces the rays on its hardware, and decides how to lay out and order
// the work there
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md). The
// backends are src/device/cpu/ and src/device/gpu/. The mathematics of light is
// the same code for both, in src/render/backend/.
//
// What takes the devices through the frames is the frame pipeline
// (include/umbra/device/pipeline/frame_render.h). The name of a device, such as
// "cpu0", comes from include/umbra/contract/metric/device_kind.h.

#pragma once

#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/device_kind.h"  // IWYU pragma: export
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/pipeline/memory_estimate.h"
#include "umbra/render/backend/guiding/field_arrays.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::pipeline {

// A device: what a render runs on. It renders from its own memory only.
//
// The frame pipeline calls Commit, then Render for each render product of the
// frame, in order. It may call Render again on a product that gets more passes
// later (include/umbra/device/pipeline/frame_render.h). Then it does the same
// for the next frame.
//
// Each device has a host thread of its own, which makes all of these calls. So
// Commit and Render never run at once on one device. The devices do work at the
// same time as each other, and two of them may be on different products.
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

  // Makes the device's programs ready, before its first commit. Gives the
  // time it took when the device compiled them. Gives none when the device has
  // no programs to compile, as this default and a CPU device, or when a cache
  // held them. A device that is not called first does the same work at its
  // first render, inside the render's time. Fails with the cause when the
  // device cannot make its programs ready. The device's render then fails in
  // the same way.
  [[nodiscard]] virtual std::expected<
      std::optional<contract::metric::PhaseTime>, base::core::Error>
  CompilePrograms();

  // Copies what `changes` gives into the device's own memory. Builds or
  // updates the render data from the copy, and drops what it built from the
  // prims removed. It reads `changes` only during the call.
  //
  // Fails with kResourceExhausted when the device runs out of memory as it
  // commits. The render goes on without the device, so this is no error of
  // the render. The device stopped halfway, and may hold only a part of the
  // frame's render data. A later change set gives only what changed since, so
  // it can never complete the part that is missing. So the device sits out the
  // rest of the run: it gets no change set and no pass again
  // (docs/adr/0036-frames-render-one-after-another.md). The device may drop
  // what it holds then, and the CPU device does. Whatever it keeps goes when
  // it is destroyed.
  //
  // Fails with the cause on any other failure, and the render then stops.
  [[nodiscard]] virtual std::expected<void, base::core::Error> Commit(
      const contract::prim::ChangeSet& changes) = 0;

  // Holds `field`, the guiding field of the frame that the device committed
  // last, for every product of the frame, or no field when `field` is null.
  // The device copies the field into its own memory, and reads `field` only
  // during the call. The field stays fixed until the next commit, which drops
  // it. The frame pipeline calls Guide after Commit and before the frame's
  // first Render (ProductEvents::Guide, in
  // include/umbra/device/pipeline/frame_render.h). By default the device
  // ignores the field, and renders as without one. Fails with the cause when
  // the device cannot copy the field, as a GPU without the memory for it. The
  // device then holds no field, and the render stops, as for a learning phase
  // that fails (ProductEvents::Guide).
  [[nodiscard]] virtual std::expected<void, base::core::Error> Guide(
      const render::backend::guiding::FieldArrays* UMBRA_NULLABLE field);

  // Traces the passes `passes` of the small image of a learning phase, which
  // `frame` describes, and returns a light sample of each of the first
  // contract::pass::kMostSampledBounces bounces of each path
  // (include/umbra/contract/pass/learning.h). The paths follow the field that
  // the device holds (Guide), or the materials alone without one. When
  // `frame` has vars, the device also writes its film of the passes into
  // `film`: the counts, then each var's plane, as contract::film::PlanFilm
  // lays them out for `frame`. `film` holds at least that many floats then,
  // and is empty for a frame with no vars. Nothing goes into a host film. The
  // frame pipeline's caller calls Learn on the device's thread, after Commit
  // and before the frame's first Render. The device traces into an array of
  // samples that it keeps from one call to the next, and makes again only for
  // a larger call, and returns a copy of the samples kept. Fails with
  // kFailedPrecondition by default, for a device that keeps no light sample.
  [[nodiscard]] virtual std::expected<std::vector<contract::pass::LightSample>,
                                      base::core::Error>
  Learn(const contract::product::FrameParameters& frame,
        const contract::film::PassBatch& passes, std::span<float> film);

  // Estimates what the device would hold once it had committed `changes`
  // and rendered each of `products`, and holds none of it: by prim and by
  // kind, as ranges of bytes, with the bytes of no prim and the device's
  // capacity (include/umbra/device/pipeline/memory_estimate.h). `changes` is a
  // frame's whole change set, as ListPrims takes it, and the products are the
  // frame's render products. A learning phase and its guiding field are left
  // out (include/umbra/contract/pass/learning.h). It changes nothing that the
  // device holds, and allocates no device memory, only the host memory that
  // its own work needs. It is called on the device's thread, never while the
  // device commits or renders, and before or after any commit. Fails with
  // kInvalidArgument as ListPrims does, and with kFailedPrecondition by
  // default, for a device that estimates nothing.
  [[nodiscard]] virtual std::expected<MemoryEstimate, base::core::Error>
  EstimateMemory(const contract::prim::ChangeSet& changes,
                 std::span<const contract::product::FrameParameters> products);

  // What the device's last commit did, as the device counted it while it
  // committed (see include/umbra/contract/metric/commit_figures.h). The caller
  // reads it once Commit has returned, never while the device renders. After
  // a commit that ran out of memory (kResourceExhausted), the bytes held are
  // those the device held as it failed, by kind, before it dropped anything:
  // what filled its memory. They stay so for the rest of the run, which the
  // device sits out. It is zeros by default, for a device that counts nothing.
  [[nodiscard]] virtual contract::metric::CommitFigures last_commit() const;

  // Renders the render product that `frame` describes, from what the device
  // committed
  // (docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md):
  // 1. It takes zones of image tiles from `passes` until `passes` gives it
  //    none. Other devices take the other image tiles at the same time.
  // 2. It renders each image tile of a zone through all its passes into its
  //    device film, as a running mean over the passes it renders.
  // 3. It writes its film into `film`, each pixel's count included, with
  //    the passes of each zone. It does so once after its last zone. It also
  //    does so between two steps, whenever `frame`'s copy request asks.
  //
  // A device that takes no zone leaves `film` as it was. `batches` counts the
  // batches, the passes and the waits of the device. It also keeps each batch
  // when it has room for records.
  //
  // Fails with the cause when the device cannot render. Before it fails, it
  // tells `passes` the passes it lost: those it took that no film in `film`
  // holds (ImageTileCounter::Lose). The render then stops, unless the device
  // sits out (CanSitOut).
  [[nodiscard]] virtual std::expected<void, base::core::Error> Render(
      const contract::product::FrameParameters& frame,
      contract::pass::ImageTileCounter& passes, contract::film::HostFilm& film,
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
