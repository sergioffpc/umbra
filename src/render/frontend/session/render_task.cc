// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the render task takes a frame through HdEngine::Execute, and finishes it
// later. src/render/frontend/session/render_task.h says when Hydra calls each
// function, and why.
//
// 1. Sync reads the render tags of the settings' purposes. Then it has the
//    delegate choose the shutter, then the dicing view over the shutter,
//    then place the lights over the shutter.
// 2. Prepare keeps the render index.
// 3. Execute runs after the commit's build, and takes what it gave from the
//    delegate. If the build failed, Execute keeps the error, which the session
//    reports, and returns. Otherwise it gives the frame in progress the render
//    settings, the frame parameters and the change set. The render passes read
//    the first two from there. Then it calls Begin.
// 4. Begin makes a render pass for each of the frame's products. The frame
//    before may still render, with passes of its own. Then, for each product in
//    turn:
//    a. Bind makes the product's buffers, set to 0, and the pass state that
//       says which buffer holds which render var.
//    b. The render node's ProductPasses gives the product's feed, from which
//       the devices take the product's sample passes.
//    c. The product's render pass prepares its render into the buffers.
//    When a product cannot be prepared, the frame fails before any product
//    renders. Otherwise the frame is held for the frame pipeline until the
//    session commits it. The first frame creates the pipeline.
// 5. The frame pipeline has each device commit the change set as it moves to
//    the frame, and then render the products. It tells the frame as each
//    product starts, becomes the oldest, and is finished. The frame tells the
//    product's render pass, which keeps its figures in the product's
//    statistics.
// 6. Finish finishes the frame that the devices have, on the calling thread. It
//    finishes each product in order, once every device has returned from it. A
//    device's error fails the frame. Otherwise the first product that failed
//    fails it.

#include "render_task.h"

#include <pxr/base/gf/vec3i.h>
#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/renderPassState.h>
#include <pxr/imaging/hd/repr.h>
#include <pxr/imaging/hd/rprimCollection.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/task.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/usd/sdf/path.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "frames_in_progress.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/contract/product/buffer_layout.h"
#include "umbra/device/pipeline/frame_render.h"
#include "umbra/render/frontend/delegate/hydra.h"
#include "umbra/render/frontend/delegate/render_pass.h"
#include "umbra/render/frontend/delegate/render_settings.h"

namespace umbra::render::frontend::session {
namespace {

// The path of the task, in the style of a prim's. The render index knows no
// such path. The task names its render buffers under it.
const pxr::SdfPath& TaskPath() {
  static const pxr::SdfPath kPath("/__umbraRenderTask");
  return kPath;
}

// Creates a render buffer of `product`, the `index`th, set to 0. It is the
// `slot`th of the product's buffers, with `channels` channels over its data
// window. An error names it `what`. Its path, under the task's, is unique
// per product and slot.
std::expected<std::unique_ptr<delegate::RenderBuffer>, base::core::Error>
CreateBuffer(const delegate::RenderProduct& product,
             base::quantity::ProductIndex index, std::size_t slot,
             base::quantity::ChannelCount channels, std::string_view what) {
  auto buffer = std::make_unique<delegate::RenderBuffer>(TaskPath().AppendChild(
      pxr::TfToken(std::format("product{}_{}", index, slot))));
  if (!buffer->Allocate(
          pxr::GfVec3i(product.window.width(), product.window.height(), 1),
          delegate::FloatFormat(channels), false)) {
    return std::unexpected(base::core::Error(
        base::core::ErrorCode::kInternal,
        std::format("{}: no render buffer of {} channels for {}", product.file,
                    channels, what)));
  }
  return buffer;
}

// Creates the render buffers of `product`, the `index`th, set to 0.
// `layout` is the product's layout, one buffer per render var, each named
// after its var.
std::expected<ProductBuffers, base::core::Error> CreateBuffers(
    const delegate::RenderProduct& product,
    const contract::product::BufferLayout& layout,
    base::quantity::ProductIndex index) {
  ProductBuffers buffers;
  buffers.reserve(layout.slots.size());
  for (const contract::product::BufferSlot& slot : layout.slots) {
    const std::size_t position = buffers.size();
    auto buffer = CreateBuffer(product, index, position, slot.channels,
                               product.vars.at(position).name);
    if (!buffer.has_value()) {
      return std::unexpected(std::move(buffer.error()));
    }
    buffers.push_back(*std::move(buffer));
  }
  return buffers;
}

// The AOV bindings of `buffers`, the buffers that CreateBuffers gives
// `layout`. Hydra binds each by the name that AovName gives its source.
pxr::HdRenderPassAovBindingVector BindingsOf(
    const contract::product::BufferLayout& layout,
    const ProductBuffers& buffers) {
  pxr::HdRenderPassAovBindingVector bindings;
  bindings.reserve(buffers.size());
  for (const auto& [slot, buffer] : std::views::zip(layout.slots, buffers)) {
    pxr::HdRenderPassAovBinding& binding = bindings.emplace_back();
    binding.aovName = delegate::AovName(slot.source);
    binding.renderBuffer = buffer.get();
    binding.renderBufferId = buffer->GetId();
  }
  return bindings;
}

// The feed of `product`, the `index`th product among those of `passes`. It
// fails with kInvalidArgument when `passes` has no such product.
std::expected<contract::pass::PassFeed*, base::core::Error> FeedOf(
    contract::pass::ProductPasses& passes, base::quantity::ProductIndex index,
    const delegate::RenderProduct& product) {
  contract::pass::PassFeed* const UMBRA_NULLABLE feed = passes.FeedOf(index);
  if (feed == nullptr) {
    return std::unexpected(base::core::Error(
        base::core::ErrorCode::kInvalidArgument,
        std::format("render product {} has no passes: the frame was "
                    "announced with fewer products",
                    product.file)));
  }
  return feed;
}

}  // namespace

RenderTask::RenderTask(delegate::RenderDelegate& delegate,
                       pxr::SdfPath settings,
                       contract::pass::ProductPasses* UMBRA_NULLABLE passes)
    : pxr::HdTask(TaskPath()),
      delegate_(&delegate),
      settings_(std::move(settings)),
      passes_(passes) {}

void RenderTask::Sync(pxr::HdSceneDelegate* UMBRA_NULLABLE /*delegate*/,
                      pxr::HdTaskContext* /*context*/,
                      pxr::HdDirtyBits* dirty_bits) {
  // By now Hydra has synced the render settings, the cameras and the lights.
  // It syncs the meshes after this.
  render_tags_ = delegate_->RenderTags(settings_);
  delegate_->ChooseShutter(settings_);
  delegate_->ChooseDicing(settings_);
  delegate_->Place(render_tags_);
  *dirty_bits = pxr::HdChangeTracker::Clean;
}

void RenderTask::Prepare(pxr::HdTaskContext* /*context*/,
                         pxr::HdRenderIndex* index) {
  index_ = index;
}

void RenderTask::Execute(pxr::HdTaskContext* /*context*/) {
  // CommitResources has run since the syncs, and built the change set.
  std::optional<std::expected<delegate::Committed, base::core::Error>>
      committed = delegate_->TakeCommitted();
  if (!committed.has_value()) {
    result_ = std::unexpected(base::core::Error(
        base::core::ErrorCode::kInternal, "Hydra did not commit the prims"));
    return;
  }
  if (!committed->has_value()) {
    result_ = std::unexpected(std::move(committed->error()));
    return;
  }
  if (frame_ == nullptr) {
    result_ = std::unexpected(base::core::Error(
        base::core::ErrorCode::kInternal, "the render task has no frame"));
    return;
  }
  delegate::Committed& taken = **committed;
  frame_->Adopt(std::move(taken.settings), taken.frame,
                std::move(taken.changes));
  if (passes_ == nullptr) {
    result_ = std::move(taken.description);
    return;
  }
  result_ = Begin(*frame_).transform(
      [&taken] { return std::move(taken.description); });
}

const pxr::TfTokenVector& RenderTask::GetRenderTags() const {
  return render_tags_;
}

std::optional<std::expected<std::string, base::core::Error>>
RenderTask::TakeResult() {
  return std::exchange(result_, std::nullopt);
}

std::expected<void, base::core::Error> RenderTask::Begin(
    FrameInProgress& frame) {
  if (index_ == nullptr || passes_ == nullptr) {
    return std::unexpected(base::core::Error(
        base::core::ErrorCode::kInternal, "the render task was not prepared"));
  }
  MakeRoom(frame, *index_);
  auto renders = PrepareAll(frame);
  if (!renders.has_value()) {
    return std::unexpected(std::move(renders.error()));
  }
  if (!pipeline_.has_value()) {
    pipeline_.emplace(delegate_->devices());
  }
  contract::pass::ProductPasses& passes = *passes_;
  frame.Hold(*pipeline_, *std::move(renders), passes.Guidance());
  return {};
}

std::expected<void, base::core::Error> RenderTask::Finish(
    FrameInProgress& frame) {
  if (!frame.IsHanded() || !pipeline_.has_value()) {
    return std::unexpected(
        base::core::Error(base::core::ErrorCode::kInternal,
                          "the frame was not handed to the devices"));
  }
  const auto rendered = pipeline_->Finish();
  // A device's error comes first. The passes' results are taken either way,
  // so none is left behind.
  auto finished = FirstResultOf(frame.products());
  if (!rendered.has_value()) {
    return std::unexpected(rendered.error());
  }
  return finished;
}

void RenderTask::MakeRoom(FrameInProgress& frame,
                          pxr::HdRenderIndex& render_index) {
  const std::vector<delegate::RenderProduct>& products =
      frame.settings().products;
  std::vector<contract::metric::ProductStatistics>& statistics =
      frame.statistics().products;
  statistics.assign(products.size(), contract::metric::ProductStatistics());
  for (const auto& [product, figures] : std::views::zip(products, statistics)) {
    figures.file = product.file;
  }
  // The host films of a product this frame lacks give their memory up.
  delegate_->film_carry().Keep(base::quantity::ProductCount(
      static_cast<std::uint32_t>(products.size())));
  // The pass's collection is a formality of Hydra. The devices render what
  // the commit gave them.
  std::vector<FrameProduct> made(products.size());
  for (FrameProduct& product : made) {
    product.pass = std::static_pointer_cast<delegate::RenderPass>(
        delegate_->CreateRenderPass(
            &render_index, pxr::HdRprimCollection(
                               pxr::HdTokens->geometry,
                               pxr::HdReprSelector(pxr::HdReprTokens->hull))));
  }
  frame.products() = std::move(made);
}

std::expected<std::vector<device::pipeline::ProductRender>, base::core::Error>
RenderTask::PrepareAll(FrameInProgress& frame) {
  const std::size_t products = frame.products().size();
  std::vector<device::pipeline::ProductRender> renders;
  renders.reserve(products);
  const base::quantity::ProductIndex end(static_cast<std::uint32_t>(products));
  for (base::quantity::ProductIndex index; index < end; ++index) {
    if (auto prepared = Prepare(frame, index); !prepared.has_value()) {
      return std::unexpected(std::move(prepared.error()));
    }
    const device::pipeline::ProductRender* UMBRA_NULLABLE const render =
        frame.products().at(index.Position()).pass->render();
    if (render == nullptr) {
      return std::unexpected(
          base::core::Error(base::core::ErrorCode::kInternal,
                            "the render pass prepared nothing"));
    }
    renders.push_back(*render);
  }
  return renders;
}

std::expected<void, base::core::Error> RenderTask::FirstResultOf(
    std::span<const FrameProduct> products) {
  std::expected<void, base::core::Error> first;
  for (const FrameProduct& product : products) {
    auto result = product.pass->TakeResult();
    if (first.has_value() && !result.has_value()) {
      first = std::move(result);
    }
  }
  return first;
}

std::expected<void, base::core::Error> RenderTask::Bind(
    FrameProduct& into, const delegate::RenderProduct& product,
    base::quantity::ProductIndex index) {
  const contract::product::BufferLayout layout =
      contract::product::LayoutOf(product);
  auto buffers = CreateBuffers(product, layout, index);
  if (!buffers.has_value()) {
    return std::unexpected(std::move(buffers.error()));
  }
  into.buffers = *std::move(buffers);
  into.state = std::make_shared<pxr::HdRenderPassState>();
  into.state->SetAovBindings(BindingsOf(layout, into.buffers));
  return {};
}

std::expected<void, base::core::Error> RenderTask::Prepare(
    FrameInProgress& frame, base::quantity::ProductIndex index) {
  const delegate::RenderProduct& product =
      frame.settings().products.at(index.Position());
  FrameProduct& into = frame.products().at(index.Position());
  if (passes_ == nullptr) {
    return std::unexpected(base::core::Error(base::core::ErrorCode::kInternal,
                                             "the render task has no passes"));
  }
  contract::pass::ProductPasses& passes = *passes_;
  if (auto bound = Bind(into, product, index); !bound.has_value()) {
    return bound;
  }
  const auto feed = FeedOf(passes, index, product);
  if (!feed.has_value()) {
    return std::unexpected(feed.error());
  }
  delegate::RenderPass& pass = *into.pass;
  pass.SetProduct(product, frame.parameters(),
                  frame.statistics().products.at(index.Position()),
                  {.passes = &passes, .index = index, .feed = *feed});
  pass.Execute(into.state, render_tags_);
  if (pass.render() != nullptr) {
    return {};
  }
  auto result = pass.TakeResult();
  if (result.has_value()) {
    return std::unexpected(base::core::Error(
        base::core::ErrorCode::kInternal, "the render pass prepared nothing"));
  }
  return result;
}

}  // namespace umbra::render::frontend::session
