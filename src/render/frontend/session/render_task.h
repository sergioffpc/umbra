// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's render task: the code of umbra that Hydra runs in the middle of a
// frame. It joins the sync, the commit and the render of the frame.
//
// The problem. Hydra, OpenUSD's framework for renderers, runs a frame in one
// call, HdEngine::Execute. It syncs the prims, the objects of the stage, in an
// order of its own (include/umbra/render/frontend/delegate/hydra.h). But the
// meshes depend on choices that are umbra's. A mesh that moves is sampled while
// the camera's shutter is open. A smooth surface is cut into triangles that
// look small from the camera. So umbra has to look at the camera after it has
// synced, and before any mesh syncs.
//
// The solution. HdEngine::Execute takes a list of tasks, and calls each task at
// fixed points of the frame. umbra gives it one task. The frame then runs like
// this:
//
//   what syncs or runs                what the render task does
//   1. render settings
//   2. cameras, lights, materials
//   3. the task's Sync                chooses the shutter and the dicing view,
//                                     and places the lights
//   4. meshes, in parallel
//   5. the task's Prepare             keeps the render index
//   6. the render delegate's          -
//      CommitResources
//   7. the task's Execute             prepares the products, and holds the
//                                     frame for the devices
//
// Hydra calls the prims of step 1 bprims, those of step 2 sprims, and those of
// step 4 rprims. Step 6 builds the change set, the list of what the devices
// have to change.
//
// The task renders nothing itself. In step 7 it prepares the frame's render
// products, the image files (include/umbra/contract/product/render_vars.h). For
// each it makes the render buffers, the memory that the image goes into. The
// session gives the frame to the devices later, when it commits the frame
// (FrameInProgress::Hand). The devices then render it on threads of their own
// (include/umbra/device/pipeline/frame_render.h). So HdEngine::Execute returns
// before the frame renders, and the host can sync the next frame. At the end,
// the session has the task finish the frame (Finish).
//
// Each frame's render passes and render buffers belong to the frame in
// progress (src/render/frontend/session/frames_in_progress.h), which the task
// fills.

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

// umbra's task that runs in HdEngine::Execute, as the file description says.
// The meshes it has Hydra sync are those of the purposes that the settings
// include. A purpose is a mark of the stage, such as "render" or "proxy", that
// says what a prim is for. Once the delegate has built the frame's change set,
// the task gives the frame in progress what the commit gave. Then it prepares
// each product of the committed settings:
//
// - Each product gets a render pass of its own. The pass keeps the
//   product's figures in the frame's statistics.
// - Each product renders into render buffers that the task creates for the
//   frame. They are set to 0 and sized to the product's data window.
// - A product has one buffer per render var. Hydra calls a render var an AOV,
//   and binds the buffer by an AOV name, which AovName gives.
// - Each product takes its passes from the feed of its index among the
//   render node's ProductPasses. It gives that feed its films as partial
//   films.
//
// The frame owns the passes, the buffers and the pass states that bind them.
// So the task can prepare a frame while the frame before renders with its own.
// The frame holds them from the devices until the session commits it.
class RenderTask final : public pxr::HdTask {
 public:
  // Syncs the prims of the render index whose render delegate is `delegate`.
  // The products take their passes from `passes`, which hands them their
  // feeds and takes their partial films. The delegate and `passes` outlive
  // the task. With no `passes`, the task only syncs: a frame takes what the
  // commit gave, and prepares no product, as a session that estimates a
  // frame wants (Session::EstimateFrame).
  RenderTask(delegate::RenderDelegate& delegate UMBRA_LIFETIMEBOUND,
             pxr::SdfPath settings,
             contract::pass::ProductPasses* UMBRA_NULLABLE passes
                 UMBRA_LIFETIMEBOUND);

  // Runs after the cameras and lights sync, and before the meshes. It takes
  // these steps, in this order, since a later one needs an earlier one:
  //
  // 1. It reads the render tags, Hydra's name for the purposes that the
  //    settings include.
  // 2. It has the delegate choose the shutter.
  // 3. It has the delegate choose the dicing view, the camera's view over the
  //    shutter, by which smooth surfaces are cut into triangles
  //    (include/umbra/render/frontend/subdivision/dicing.h).
  // 4. It has the delegate place the lights with those render tags, over the
  //    shutter.
  //
  // It always leaves the task clean, so Hydra takes it as synced.
  void Sync(pxr::HdSceneDelegate* UMBRA_NULLABLE delegate,
            pxr::HdTaskContext* context, pxr::HdDirtyBits* dirty_bits) override;
  // Keeps `index`, the render index that Execute creates the render passes
  // on.
  void Prepare(pxr::HdTaskContext* context, pxr::HdRenderIndex* index) override;
  // Runs after CommitResources. Unless the commit failed, it takes what the
  // commit gave into the frame that SetFrame set. Then, with passes, it
  // prepares the products and holds the frame for the devices. It keeps whether
  // it could, for TakeResult.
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
  // task. Null for a task that only syncs.
  contract::pass::ProductPasses* UMBRA_NULLABLE passes_;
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
