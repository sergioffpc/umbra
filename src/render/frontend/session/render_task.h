// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's render task, which runs in HdEngine::Execute, and the render
// buffers it renders each product into.
//
// Hydra runs a frame as tasks. HdEngine::Execute does three things in order:
//
// 1. It syncs the prims, and the tasks' Sync among them.
// 2. It has the render delegate commit.
// 3. It runs each task's Execute.
//
// umbra has one task, which steers both halves of the render delegate's
// sync-then-commit model (include/umbra/render/frontend/delegate/hydra.h):
//
// - Its Sync runs between the sprims and the rprims. It has the delegate
//   choose the shutter, the dicing view and the lights' placement.
// - Its Execute prepares the frame's render products, with the change set
//   that the commit built. The devices get them once the session commits the
//   frame (FrameInProgress::Hand).
//
// The devices render the frames one after another
// (include/umbra/device/pipeline/frame_render.h). Each device moves to the next
// product as it finds no pass left in its own. So the host syncs the next frame
// while the devices render one. Then the task finishes the frame (Finish).
//
// Each frame's render passes and render buffers belong to the frame in
// progress (src/render/frontend/session/frames_in_progress.h), which the task
// fills. include/umbra/contract/product/render_vars.h explains render products
// and the render vars that a buffer holds.

#pragma once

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
#include <span>
#include <string>
#include <vector>

#include "frames_in_progress.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/device/pipeline/frame_render.h"
#include "umbra/render/frontend/delegate/hydra.h"
#include "umbra/render/frontend/delegate/render_settings.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::session {

namespace pxr = PXR_NS;

// umbra's task that runs in HdEngine::Execute. It syncs the rprims of the
// purposes that the settings include, over the shutter it chooses. Once the
// delegate has built the frame's change set, the task gives the frame in
// progress what the commit gave. Then it prepares each product of the
// committed settings:
//
// - Each product gets a render pass of its own. The pass keeps the
//   product's figures in the frame's statistics.
// - Each product renders into render buffers that the task creates for the
//   frame. They are set to 0 and sized to the product's data window.
// - A product has one buffer per render var. Hydra binds it by the AOV name
//   AovName of the var's source.
// - A product with a denoised var also has one buffer per denoise input
//   that it has no var of. The coordinator node denoises from those inputs.
// - Each product takes its passes from the feed of its index among the
//   render node's ProductPasses. It gives that feed its films as partial
//   films.
//
// The frame owns the passes, the buffers and the pass states that bind them.
// So a frame prepares while the frame before renders. The frame holds them
// from the devices until the session commits it.
class RenderTask final : public pxr::HdTask {
 public:
  // Syncs the prims of the render index whose render delegate is `delegate`.
  // The products take their passes from `passes`, which hands them their
  // feeds and takes their partial films. The delegate and `passes` outlive
  // the task.
  RenderTask(delegate::RenderDelegate& delegate UMBRA_LIFETIMEBOUND,
             pxr::SdfPath settings,
             contract::pass::ProductPasses& passes UMBRA_LIFETIMEBOUND);

  // Runs after the sprims sync and before the rprims. It reads the render
  // tags of the settings. Then it has the delegate choose the shutter, choose
  // the dicing view, and place the lights, in that order. Each step depends
  // on the one before. It always leaves the task clean.
  void Sync(pxr::HdSceneDelegate* UMBRA_NULLABLE delegate,
            pxr::HdTaskContext* context, pxr::HdDirtyBits* dirty_bits) override;
  // Keeps `index`, the render index that Execute creates the render passes
  // on.
  void Prepare(pxr::HdTaskContext* context, pxr::HdRenderIndex* index) override;
  // Runs after CommitResources. Unless the commit failed, it takes what the
  // commit gave into the frame that SetFrame set. Then it prepares the
  // products and holds the frame for the devices. It keeps whether it could,
  // for TakeResult.
  void Execute(pxr::HdTaskContext* context) override;
  // The render tags that Sync read. Hydra syncs only the rprims with those
  // tags.
  [[nodiscard]] const pxr::TfTokenVector& GetRenderTags() const override;

  // What the last Execute gave. Once Execute held the frame for the devices,
  // it is the commit's description, for the debug line that counts the
  // prims. It is empty before Execute. It fails with one of:
  //
  // - the commit's error;
  // - kInternal when Hydra did not commit;
  // - the error of the product that failed to prepare, which stops the
  //   render.
  [[nodiscard]] std::optional<std::expected<std::string, base::core::Error>>
  TakeResult();

  // Sets the frame that the next Execute prepares. The frame outlives its
  // Finish.
  void SetFrame(FrameInProgress& frame UMBRA_LIFETIME_CAPTURE_BY_THIS) {
    frame_ = &frame;
  }

  // Finishes `frame`, the frame the devices render, on the calling thread.
  // The host may sync the next frame meanwhile. It tells each product's pass,
  // in order, once every device has returned from the product. It fails with
  // one of:
  //
  // - a device's error, naming the device;
  // - the error of the first product that failed, which stops the render;
  // - kInternal when the frame was never handed to the devices.
  [[nodiscard]] std::expected<void, base::core::Error> Finish(
      FrameInProgress& frame);

 private:
  // Holds the products of `frame` for the devices. The frame has taken what
  // its commit gave.
  [[nodiscard]] std::expected<void, base::core::Error> Begin(
      FrameInProgress& frame);
  // Creates, into `into`, the render buffers of `product`, the `index`th,
  // set to 0, and the render pass state that binds them.
  [[nodiscard]] static std::expected<void, base::core::Error> Bind(
      FrameProduct& into, const delegate::RenderProduct& product,
      base::quantity::ProductIndex index);
  // Makes room in `frame` for its products, on `render_index`. Each product
  // gets its statistics, named after its file, and a render pass.
  void MakeRoom(FrameInProgress& frame, pxr::HdRenderIndex& render_index);
  // Prepares the render of every product of `frame` once the passes are
  // created, as Prepare does. It fails with the first product's error.
  [[nodiscard]] std::expected<std::vector<device::pipeline::ProductRender>,
                              base::core::Error>
  PrepareAll(FrameInProgress& frame);
  // The result of the first pass of `products` that failed. It takes every
  // pass's result.
  [[nodiscard]] static std::expected<void, base::core::Error> FirstResultOf(
      std::span<const FrameProduct> products);
  // Prepares the render of the `index`th product of `frame` once the passes
  // are created. It binds the product's buffers, and has its pass prepare it.
  [[nodiscard]] std::expected<void, base::core::Error> Prepare(
      FrameInProgress& frame, base::quantity::ProductIndex index);

  // The delegate whose prims the task syncs and whose commit it reads. The
  // delegate outlives the task.
  delegate::RenderDelegate* delegate_;
  // The path of the RenderSettings prim that the render uses.
  pxr::SdfPath settings_;
  // See GetRenderTags.
  pxr::TfTokenVector render_tags_;
  // The render index, from Prepare. It is null before Prepare.
  pxr::HdRenderIndex* UMBRA_NULLABLE index_ = nullptr;
  // Where the products' passes come from and their films go. It outlives the
  // task.
  contract::pass::ProductPasses* passes_;
  // See SetFrame. It is null before SetFrame.
  FrameInProgress* UMBRA_NULLABLE frame_ = nullptr;
  // What the last Execute gave, until TakeResult takes it.
  std::optional<std::expected<std::string, base::core::Error>> result_;
  // The devices' threads, from the first Execute on. They are destroyed
  // first, so every device has left the frame. The frames, which the
  // session owns, outlive the threads.
  std::optional<device::pipeline::FramePipeline> pipeline_;
};

}  // namespace umbra::render::frontend::session

UMBRA_ASSUME_NONNULL_END
