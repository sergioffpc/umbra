// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The task of umbra's that runs in HdEngine::Execute, and the render
// buffers it renders each product into.
//
// Hydra runs a frame as tasks: HdEngine::Execute syncs the prims, the
// tasks' Sync among them, has the render delegate commit, then runs each
// task's Execute. umbra has one task, which steers both halves of the
// render delegate's sync-then-commit model: its Sync, between the sprims
// and the rprims, has the delegate choose the shutter, the dicing view and
// the lights' placement, and its Execute hands the frame's render products,
// with the change set the commit built, to the devices (see
// src/delegate/hydra.h). The devices render the frames one after another,
// each device moving to the next product, and to the next frame, as it
// finds no pass left in its own (see src/delegate/frame_render.h), so that
// Execute returns while they render: the host syncs the next frame
// meanwhile, then finishes the frame (FinishOldest). Two sets of render
// passes and render buffers alternate, one for each frame in progress.
// Render products and the render vars a buffer holds are explained in
// src/delegate/render_vars.h.

#ifndef UMBRA_DELEGATE_RENDER_TASK_H_
#define UMBRA_DELEGATE_RENDER_TASK_H_

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/renderPassState.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/task.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "buffer_layout.h"
#include "denoiser.h"
#include "frame_render.h"
#include "hydra.h"
#include "render_pass.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/frame_statistics.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/delegate/session.h"
#include "umbra/device/device.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// The render buffers of a rendered product: one per var, in its order, then
// one per input of its denoise (color, normal, albedo) it has no var of,
// which no file holds.
using ProductBuffers = std::vector<std::unique_ptr<RenderBuffer>>;

// What a frame's commit is told as each device has committed it, on that
// device's thread: the device, and the time its commit took, between two
// reads of the clock on that thread.
using DeviceCommitted = std::function<void(
    const device::Device& device, std::chrono::steady_clock::duration time)>;

// The task of umbra's that runs in HdEngine::Execute. It syncs the rprims of
// the purposes the settings include, over the shutter it chooses. Once the
// delegate has built the frame's change set, it has each device commit it
// as the device moves to the frame, and render each product of the settings
// committed through a render pass of its own, which keeps the product's
// figures in the frame's statistics, into render buffers it creates, sized
// to the product's data window: one per var, whose AOV is AovName of its
// source, and, for a product with a denoised var, one per input of the
// denoise it has no var of. There are two sets of render passes, buffers
// and pass states, which the frames take in turn, so that a frame prepares
// while the one before renders. A product's buffers, and the render pass
// state that binds them, are kept across the frames of their set while its
// buffer layout (LayoutOf) does not change, holding the pixels of two
// frames before until the devices render over them; they are created
// again, set to 0, when it does. The denoiser of the denoised vars is
// created for the first product that has one, and serves every later
// product and frame. With a progress, it tells it the frame's products as
// they start, each with the vars its devices render, so that a checkpoint
// can read them; with a run control, it renders no further product once the
// run is asked to stop.
class RenderTask final : public pxr::HdTask {
 public:
  // Syncs the prims of the render index whose render delegate is
  // `delegate`, denoises on `denoise_device` and shows the products on
  // `display`, if any; both outlive it.
  RenderTask(RenderDelegate& delegate UMBRA_LIFETIMEBOUND,
             pxr::SdfPath settings, DenoiseDevice denoise_device,
             Display* UMBRA_NULLABLE display UMBRA_LIFETIMEBOUND);

  // Tells `progress`, if any, how far each frame is, and stops once
  // `control`, if any, asks; both outlive it. Neither is, until this is
  // called.
  void SetTracking(
      FrameProgress* UMBRA_NULLABLE progress UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const RunControl* UMBRA_NULLABLE control UMBRA_LIFETIME_CAPTURE_BY_THIS);

  // Has the next frame's products start from `resumed`'s, those of the
  // frame a resumed run takes up from its checkpoint, each from the one of
  // its index; none, null, renders them from nothing. `resumed` outlives
  // the next Execute.
  void SetResumed(const CheckpointFrame* UMBRA_NULLABLE resumed
                      UMBRA_LIFETIME_CAPTURE_BY_THIS) {
    resumed_ = resumed;
  }

  // Runs after the sprims sync and before the rprims: reads the render tags
  // of the settings, then has the delegate choose the shutter and the
  // dicing view and place the lights, in that order, as each depends on
  // the one before. Always leaves the task clean.
  void Sync(pxr::HdSceneDelegate* UMBRA_NULLABLE delegate,
            pxr::HdTaskContext* context, pxr::HdDirtyBits* dirty_bits) override;
  // Keeps `index`, which Execute creates the render passes on.
  void Prepare(pxr::HdTaskContext* context, pxr::HdRenderIndex* index) override;
  // Runs after CommitResources: unless the commit failed, prepares the
  // products and hands them to the devices, with the change set, keeping
  // whether it could for TakeResult; it returns while they render. A run
  // asked to stop hands them nothing.
  void Execute(pxr::HdTaskContext* context) override;
  // The render tags Sync read: Hydra syncs only the rprims tagged so.
  [[nodiscard]] const pxr::TfTokenVector& GetRenderTags() const override;

  // Whether the last Execute handed the frame to the devices, or the run
  // was asked to stop; fails with the error of the product that failed to
  // prepare, which stops the render. None when the commit failed, or before
  // Execute.
  [[nodiscard]] std::optional<std::expected<void, core::Error>> TakeResult();

  // Sets the frame the next Execute hands the devices, none for the default
  // time, as the progress names it, the statistics its products' figures go
  // to, and what each device's commit of it tells, on the device's thread;
  // the statistics and `committed` outlive its FinishOldest.
  void SetFrame(std::optional<double> frame,
                FrameStatistics& statistics UMBRA_LIFETIME_CAPTURE_BY_THIS,
                DeviceCommitted committed);

  // Waits until every device has committed the frame Execute handed them
  // last, or never will: its change set, and the host copies it views, may
  // then change.
  void AwaitCommitted();

  // Finishes the oldest frame Execute handed the devices and that is not
  // finished, on the calling thread, while the devices render the next:
  // merges and denoises each of its products, in order, once every device
  // has returned from it. Gives how it ended: stopped when the run was
  // asked to stop before every product rendered whole, or before Execute
  // handed it. Fails with a device's error, naming it, or that of the
  // first product that failed, which stops the render.
  [[nodiscard]] std::expected<FrameEnd, core::Error> FinishOldest();

  // The render buffers of each product of the frame finished last, in the
  // settings' order.
  [[nodiscard]] std::span<const ProductBuffers> buffers() const
      UMBRA_LIFETIMEBOUND;

 private:
  // Whether a frame was handed to the devices.
  enum class Handed : std::uint8_t {
    // No: the run was asked to stop first.
    kNo,
    // Yes: the frame pipeline holds it.
    kToDevices,
  };

  // What one frame in progress renders with: the render passes, buffers,
  // layouts and pass states of its set, one per product index, created as
  // more products appear and kept across the frames of the set.
  struct FrameSet {
    // Each product's render pass, which prepares, merges and denoises it.
    std::vector<std::shared_ptr<RenderPass>> passes;
    // Each product's render buffers, which the merge writes into.
    std::vector<ProductBuffers> buffers;
    // The layout of each product's buffers.
    std::vector<BufferLayout> layouts;
    // The render pass state that binds each product's buffers, null until
    // they are created.
    std::vector<std::shared_ptr<pxr::HdRenderPassState>> states;
    // The frame's products, as the devices render them; empty while no
    // frame renders with the set.
    std::vector<ProductRender> renders;
    // What the frame's products tell its passes; null while no frame
    // renders with the set.
    std::unique_ptr<ProductEvents> events;
    // How each of the frame's products ended, once finished.
    std::vector<ProductEnd> ends;
    // The frame's number in the progress, if any.
    std::uint64_t number = 0;
    // The count of the frame's products.
    std::size_t products = 0;
    // See Handed.
    Handed handed = Handed::kNo;
  };

  // Hands the products of `committed` to the devices, with its change set,
  // until the run is asked to stop.
  [[nodiscard]] std::expected<void, core::Error> Begin(
      const Committed& committed);
  // Tells the progress, if any, that the frame of `committed` starts, with
  // its products; gives the frame's number in it.
  [[nodiscard]] std::uint64_t BeginFrame(const Committed& committed);
  // Whether the run is asked to stop.
  [[nodiscard]] bool IsStopRequested() const;
  // Binds the render buffers of `product`, the `index`th, of `set`, to its
  // render pass state: those it has, while their layout fits it, or new
  // ones.
  [[nodiscard]] static std::expected<void, core::Error> Bind(
      FrameSet& set, const RenderProduct& product, std::size_t index);
  // Makes room in `set` for `products`, the frame's, on `render_index`:
  // their buffers, layouts and pass states, their statistics, named after
  // their files, and a render pass for each product index not seen before.
  void MakeRoom(FrameSet& set, std::span<const RenderProduct> products,
                pxr::HdRenderIndex& render_index);
  // Prepares the render of every product of `committed` in `set`, once the
  // passes are created, as Prepare does; fails with the first product's
  // error.
  [[nodiscard]] std::expected<std::vector<ProductRender>, core::Error>
  PrepareAll(FrameSet& set, const Committed& committed);
  // The result of the first of `passes` that failed, taking every pass's.
  [[nodiscard]] static std::expected<void, core::Error> FirstResultOf(
      std::span<const std::shared_ptr<RenderPass>> passes);
  // Prepares the render of the `index`th product of `committed` in `set`,
  // once the passes are created: binds its buffers and has its pass
  // prepare it.
  [[nodiscard]] std::expected<void, core::Error> Prepare(
      FrameSet& set, const Committed& committed, std::size_t index);
  // The denoiser of `product`, created if it is not yet: null when it has
  // no denoised var.
  [[nodiscard]] std::expected<Denoiser * UMBRA_NULLABLE, core::Error>
  DenoiserOf(const RenderProduct& product);

  // The delegate whose prims it syncs and whose commit it reads; outlives
  // it.
  RenderDelegate* delegate_;
  // The path of the RenderSettings prim the render uses.
  pxr::SdfPath settings_;
  // Where the denoiser runs, once created.
  DenoiseDevice denoise_device_;
  // Null until a product with a denoised var renders; then kept for
  // the whole session.
  std::unique_ptr<Denoiser> denoiser_;
  // See GetRenderTags.
  pxr::TfTokenVector render_tags_;
  // The render index, from Prepare; null before.
  pxr::HdRenderIndex* UMBRA_NULLABLE index_ = nullptr;
  // The figures of the frame the next Execute hands the devices, whose
  // products it sets; see SetFrame.
  FrameStatistics* UMBRA_NULLABLE statistics_ = nullptr;
  // What each device's commit of that frame tells; see SetFrame.
  DeviceCommitted committed_;
  // What shows the products, if anything; outlives it.
  Display* UMBRA_NULLABLE display_;
  // What a checkpoint reads the frames' progress from, if anything; it
  // outlives it.
  FrameProgress* UMBRA_NULLABLE progress_ = nullptr;
  // What asks the run to stop, if anything; it outlives it.
  const RunControl* UMBRA_NULLABLE control_ = nullptr;
  // See SetResumed.
  const CheckpointFrame* UMBRA_NULLABLE resumed_ = nullptr;
  // See SetFrame.
  std::optional<double> frame_;
  // One set per frame in progress, which the frames take in turn: frame n
  // takes set n mod kFramesInProgress.
  std::array<FrameSet, kFramesInProgress> sets_;
  // The frames Execute has handed on, or tried to.
  std::uint64_t begun_ = 0;
  // The frames finished.
  std::uint64_t finished_ = 0;
  // What the last Execute gave, until TakeResult takes it.
  std::optional<std::expected<void, core::Error>> result_;
  // The devices' threads, from the first Execute on; destroyed first, so
  // that every device has left every frame before the passes go.
  std::optional<FramePipeline> pipeline_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_RENDER_TASK_H_
