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
// meanwhile, then finishes the frame (FinishOldest). Each frame's render
// passes and render buffers belong to the frame in progress
// (src/delegate/frames_in_progress.h), which the task fills. Render products
// and the render vars a buffer holds are explained in
// include/umbra/render/render_vars.h.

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

#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "frame_render.h"
#include "frames_in_progress.h"
#include "hydra.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/delegate/session.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/product_passes.h"
#include "umbra/render/denoiser.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// The task of umbra's that runs in HdEngine::Execute. It syncs the rprims of
// the purposes the settings include, over the shutter it chooses. Once the
// delegate has built the frame's change set, it gives the frame in progress
// what the commit gave, has each device commit the change set as the device
// moves to the frame, and render each product of the settings committed
// through a render pass of its own, which keeps the product's figures in the
// frame's statistics, into render buffers it creates for the frame, set to
// 0 and sized to the product's data window: one per var, whose AOV is
// AovName of its source, and, for a product with a denoised var, one per
// input of the denoise it has no var of. The frame owns the passes, the
// buffers and the pass states that bind them, so that a frame prepares
// while the one before renders. The denoiser of the denoised vars is
// created for the first product that has one, and serves every later
// product and frame. It begins the frame's progress with its products, each
// with the vars its devices render, so that a checkpoint can read them;
// with a run control, it renders no further product once the run is asked
// to stop.
class RenderTask final : public pxr::HdTask {
 public:
  // Syncs the prims of the render index whose render delegate is
  // `delegate`, denoises on `denoise_device` and shows the products on
  // `display`, if any; both outlive it. With `passes`, which outlives it
  // too, the products take their passes from its feeds and hand it their
  // films as partial films, undenoised (see LoadOptions::passes).
  RenderTask(RenderDelegate& delegate UMBRA_LIFETIMEBOUND,
             pxr::SdfPath settings, render::DenoiseDevice denoise_device,
             Display* UMBRA_NULLABLE display UMBRA_LIFETIMEBOUND,
             device::ProductPasses* UMBRA_NULLABLE passes UMBRA_LIFETIMEBOUND =
                 nullptr);

  // Stops once `control`, if any, asks; it outlives it. Nothing stops it
  // until this is called.
  void SetRunControl(
      const RunControl* UMBRA_NULLABLE control UMBRA_LIFETIME_CAPTURE_BY_THIS) {
    control_ = control;
  }

  // Has the next frame's products start from `resumed`'s, those of the
  // frame a resumed run takes up from its checkpoint, each from the one of
  // its index; none, null, renders them from nothing. `resumed` outlives
  // the next Execute.
  void SetResumed(const CheckpointFrame* UMBRA_NULLABLE resumed
                      UMBRA_LIFETIME_CAPTURE_BY_THIS) {
    resumed_ = resumed;
  }

  // Has each frame it begins go to the devices as `commit` says: at once,
  // or held until asked (FrameInProgress::Hold); at once until this is
  // called.
  void SetFrameCommit(FrameCommit commit) { commit_ = commit; }

  // Runs after the sprims sync and before the rprims: reads the render tags
  // of the settings, then has the delegate choose the shutter and the
  // dicing view and place the lights, in that order, as each depends on
  // the one before. Always leaves the task clean.
  void Sync(pxr::HdSceneDelegate* UMBRA_NULLABLE delegate,
            pxr::HdTaskContext* context, pxr::HdDirtyBits* dirty_bits) override;
  // Keeps `index`, which Execute creates the render passes on.
  void Prepare(pxr::HdTaskContext* context, pxr::HdRenderIndex* index) override;
  // Runs after CommitResources: takes what the commit gave into the frame
  // SetFrame set, unless the commit failed, then prepares the products and
  // hands the frame to the devices, keeping whether it could for
  // TakeResult; it returns while they render. A run asked to stop hands
  // them nothing.
  void Execute(pxr::HdTaskContext* context) override;
  // The render tags Sync read: Hydra syncs only the rprims tagged so.
  [[nodiscard]] const pxr::TfTokenVector& GetRenderTags() const override;

  // What the last Execute gave: the commit's description, for the debug
  // line that counts the prims, once it handed the frame to the devices,
  // or the run was asked to stop. Fails with the commit's error, kInternal
  // when Hydra did not commit, or the error of the product that failed to
  // prepare, which stops the render. None before Execute.
  [[nodiscard]] std::optional<std::expected<std::string, core::Error>>
  TakeResult();

  // Sets the frame the next Execute renders, which outlives its
  // FinishOldest.
  void SetFrame(FrameInProgress& frame UMBRA_LIFETIME_CAPTURE_BY_THIS) {
    frame_ = &frame;
  }

  // Finishes `frame`, the oldest frame Execute handed the devices and that
  // is not finished, on the calling thread, while the devices render the
  // next: merges and denoises each of its products, in order, once every
  // device has returned from it. Gives how it ended: stopped when the run
  // was asked to stop before every product rendered whole, or before
  // Execute handed it. Fails with a device's error, naming it, or that of
  // the first product that failed, which stops the render.
  [[nodiscard]] std::expected<FrameEnd, core::Error> FinishOldest(
      FrameInProgress& frame);

 private:
  // Hands the products of `frame`, which has taken what its commit gave, to
  // the devices, until the run is asked to stop.
  [[nodiscard]] std::expected<void, core::Error> Begin(FrameInProgress& frame);
  // Begins the progress of `frame` with its products.
  static void BeginProgress(FrameInProgress& frame);
  // Whether the run is asked to stop.
  [[nodiscard]] bool IsStopRequested() const;
  // Creates the render buffers of `product`, the `index`th, set to 0, and
  // the render pass state that binds them, into `into`.
  [[nodiscard]] static std::expected<void, core::Error> Bind(
      FrameProduct& into, const RenderProduct& product, std::size_t index);
  // Makes room in `frame` for its products, on `render_index`: their
  // statistics, named after their files, and a render pass for each.
  void MakeRoom(FrameInProgress& frame, pxr::HdRenderIndex& render_index);
  // Prepares the render of every product of `frame`, once the passes are
  // created, as Prepare does; fails with the first product's error.
  [[nodiscard]] std::expected<std::vector<ProductRender>, core::Error>
  PrepareAll(FrameInProgress& frame);
  // The result of the first of `products`' passes that failed, taking
  // every pass's.
  [[nodiscard]] static std::expected<void, core::Error> FirstResultOf(
      std::span<const FrameProduct> products);
  // Prepares the render of the `index`th product of `frame`, once the
  // passes are created: binds its buffers and has its pass prepare it.
  [[nodiscard]] std::expected<void, core::Error> Prepare(FrameInProgress& frame,
                                                         std::size_t index);
  // The denoiser of `product`, created if it is not yet: null when it has
  // no denoised var.
  [[nodiscard]] std::expected<render::Denoiser * UMBRA_NULLABLE, core::Error>
  DenoiserOf(const RenderProduct& product);

  // The delegate whose prims it syncs and whose commit it reads; outlives
  // it.
  RenderDelegate* delegate_;
  // The path of the RenderSettings prim the render uses.
  pxr::SdfPath settings_;
  // Where the denoiser runs, once created.
  render::DenoiseDevice denoise_device_;
  // Null until a product with a denoised var renders; then kept for
  // the whole session.
  std::unique_ptr<render::Denoiser> denoiser_;
  // See GetRenderTags.
  pxr::TfTokenVector render_tags_;
  // The render index, from Prepare; null before.
  pxr::HdRenderIndex* UMBRA_NULLABLE index_ = nullptr;
  // What shows the products, if anything; outlives it.
  Display* UMBRA_NULLABLE display_;
  // Where the products' passes come from, if not counters of their own;
  // outlives it.
  device::ProductPasses* UMBRA_NULLABLE passes_;
  // What asks the run to stop, if anything; it outlives it.
  const RunControl* UMBRA_NULLABLE control_ = nullptr;
  // See SetFrameCommit.
  FrameCommit commit_ = FrameCommit::kOnceSynced;
  // See SetResumed.
  const CheckpointFrame* UMBRA_NULLABLE resumed_ = nullptr;
  // See SetFrame; null before.
  FrameInProgress* UMBRA_NULLABLE frame_ = nullptr;
  // What the last Execute gave, until TakeResult takes it.
  std::optional<std::expected<std::string, core::Error>> result_;
  // The devices' threads, from the first Execute on; destroyed first, so
  // that every device has left every frame, and the frames, which the
  // session owns, outlive the threads.
  std::optional<FramePipeline> pipeline_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_RENDER_TASK_H_
