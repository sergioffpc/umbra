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
// the lights' placement, and its Execute renders the render products once
// the commit has given every device the frame (see src/delegate/hydra.h),
// every product at once, each device moving to the next product as it finds
// no pass left in its own (see src/delegate/frame_render.h).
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

#include <cstddef>
#include <expected>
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

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// The render buffers of a rendered product: one per var, in its order, then
// one per input of its denoise (color, normal, albedo) it has no var of,
// which no file holds.
using ProductBuffers = std::vector<std::unique_ptr<RenderBuffer>>;

// The task of umbra's that runs in HdEngine::Execute. It syncs the rprims of
// the purposes the settings include, over the shutter it chooses. Once the
// delegate has committed, it renders each product of the settings committed
// through a render pass of its own, which keeps the product's figures in
// the frame's statistics,
// into render buffers it creates, sized to the product's data window: one
// per var, whose AOV is AovName of its source, and, for a product with a
// denoised var, one per input of the denoise it has no var of. A
// product's buffers, and the render pass state that binds them, are kept
// across frames while its buffer layout (LayoutOf) does not change, holding
// the last frame's pixels until the devices render over them; they are
// created again, set to 0, when it does. The denoiser of the denoised
// vars is created for the first product that has one, and serves every
// later product and frame. With a progress, it tells it the frame's
// products as they start, each with the vars its devices render, so that a
// checkpoint can read them; with a run control, it renders no further
// product once the run is asked to stop.
class RenderTask final : public pxr::HdTask {
 public:
  // Syncs the prims of the render index whose render delegate is
  // `delegate`, denoises on `denoise_device`, keeps the products' figures in
  // `statistics` and shows the products on `display`, if any; all outlive
  // it.
  RenderTask(RenderDelegate& delegate UMBRA_LIFETIMEBOUND,
             pxr::SdfPath settings, DenoiseDevice denoise_device,
             FrameStatistics& statistics UMBRA_LIFETIMEBOUND,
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
  // Runs after CommitResources: renders the products, unless the commit
  // failed, keeping the result for TakeResult.
  void Execute(pxr::HdTaskContext* context) override;
  // The render tags Sync read: Hydra syncs only the rprims tagged so.
  [[nodiscard]] const pxr::TfTokenVector& GetRenderTags() const override;

  // What the last Execute rendered: every product, or those before the run
  // was asked to stop; fails with the error of the product that failed,
  // which stops the render. None when the commit failed, or before
  // Execute.
  [[nodiscard]] std::optional<std::expected<FrameEnd, core::Error>>
  TakeResult();

  // Sets the frame the next Execute renders, none for the default time,
  // as the progress names it.
  void SetFrame(std::optional<double> frame) { frame_ = frame; }

  // The render buffers of each product rendered last, in the settings'
  // order.
  [[nodiscard]] std::span<const ProductBuffers> buffers() const
      UMBRA_LIFETIMEBOUND {
    return buffers_;
  }

 private:
  // Renders each product of `committed`, until the run is asked to stop.
  [[nodiscard]] std::expected<FrameEnd, core::Error> Render(
      const Committed& committed);
  // Tells the progress, if any, that the frame of `committed` starts, with
  // its products.
  void BeginFrame(const Committed& committed);
  // Whether the run is asked to stop.
  [[nodiscard]] bool IsStopRequested() const;
  // Binds the render buffers of `product`, the `index`th, to its render pass
  // state: those it has, while their layout fits it, or new ones.
  [[nodiscard]] std::expected<void, core::Error> Bind(
      const RenderProduct& product, std::size_t index);
  // Makes room for `products`, the frame's, on `render_index`: their
  // buffers, layouts and pass states, their statistics, named after their
  // files, and a render pass for each product index not seen before.
  void MakeRoom(std::span<const RenderProduct> products,
                pxr::HdRenderIndex& render_index);
  // Prepares the render of every product of `committed`, once the passes
  // are created, as Prepare does; fails with the first product's error.
  [[nodiscard]] std::expected<std::vector<ProductRender>, core::Error>
  PrepareAll(const Committed& committed);
  // The result of the first of `passes` that failed, taking every pass's.
  [[nodiscard]] static std::expected<void, core::Error> FirstResultOf(
      std::span<const std::shared_ptr<RenderPass>> passes);
  // Prepares the render of the `index`th product of `committed`, once the
  // passes are created: binds its buffers and has its pass prepare it.
  [[nodiscard]] std::expected<void, core::Error> Prepare(
      const Committed& committed, std::size_t index);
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
  // The frame's figures, whose products Render sets; outlives it.
  FrameStatistics* statistics_;
  // What shows the products, if anything; outlives it.
  Display* UMBRA_NULLABLE display_;
  // What a checkpoint reads the frame's progress from, if anything, and
  // what asks the run to stop, if anything; both outlive it.
  FrameProgress* UMBRA_NULLABLE progress_ = nullptr;
  const RunControl* UMBRA_NULLABLE control_ = nullptr;
  // See SetResumed.
  const CheckpointFrame* UMBRA_NULLABLE resumed_ = nullptr;
  // See SetFrame.
  std::optional<double> frame_;
  // One render pass per product index, created as more products appear and
  // kept across frames.
  std::vector<std::shared_ptr<RenderPass>> passes_;
  // See buffers().
  std::vector<ProductBuffers> buffers_;
  // The layout of each product's buffers, and the render pass state that
  // binds them, null until they are created.
  std::vector<BufferLayout> layouts_;
  std::vector<std::shared_ptr<pxr::HdRenderPassState>> states_;
  // What the last Execute gave, until TakeResult takes it.
  std::optional<std::expected<FrameEnd, core::Error>> result_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_RENDER_TASK_H_
