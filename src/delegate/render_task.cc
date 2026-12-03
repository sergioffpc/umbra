// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the render task syncs and renders a frame.
//
// 1. Sync reads the render tags of the settings' purposes, then has the
//    delegate choose the shutter, then the dicing view over it, then place
//    the lights over it.
// 2. Prepare keeps the render index.
// 3. Execute, after the commit, takes what it committed from the delegate:
//    it returns at once if the commit failed, keeping its error, which the
//    session reports; otherwise it gives the frame in progress the render
//    settings, the frame parameters and the change set, and begins the
//    frame. The render passes read the settings and the parameters the
//    frame owns.
// 4. Begin creates a render pass for each of the frame's products, the
//    frame before possibly still rendering; then, for each product in turn,
//    Bind makes its buffers, set to 0, and the pass state binding them; the
//    denoiser is created on the first product that needs it; and the
//    product's pass prepares its render into the bound buffers. The first
//    product that fails to prepare fails the frame before any renders, and
//    a run asked to stop hands the devices nothing.
// 5. The frame pipeline, created with the first frame, has each device
//    commit the frame's change set as it moves to the frame, then render its
//    products, telling the frame as each product starts, becomes the oldest
//    and is finished, which tells the product's pass, which keeps its
//    figures in the product's statistics; with a run control, it halts the
//    render once the run is asked to stop. Begin returns while the devices
//    render.
// 6. FinishOldest finishes the oldest frame handed on, on the calling
//    thread: each product, in order, once every device has returned from
//    it. A device's error fails the frame; otherwise the first product that
//    failed does. A frame with a product stopped or never started, the run
//    being asked to stop, ends stopped.
// 7. Begin first begins the frame's progress with its products, each with
//    the vars its devices render: those of its buffer layout whose AOV a
//    device renders, named after the product's var, or after their AOV for
//    the inputs of the denoise it has no var of, in the order the render
//    pass binds their films.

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

#include <algorithm>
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

#include "frame_progress.h"
#include "frame_render.h"
#include "frames_in_progress.h"
#include "hydra.h"
#include "render_pass.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/delegate/session.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/product_passes.h"
#include "umbra/render/buffer_layout.h"
#include "umbra/render/denoiser.h"
#include "umbra/render/frame_statistics.h"

namespace umbra::delegate::internal {
namespace {

// The path of the task, which is not in the render index, and under which
// it names its render buffers.
const pxr::SdfPath& TaskPath() {
  static const pxr::SdfPath kPath("/__umbraRenderTask");
  return kPath;
}

// Whether `product` has a var of `source`.
bool HasVar(const RenderProduct& product, RenderVarSource source) {
  return std::ranges::contains(product.vars, source, &RenderVar::source);
}

// A render buffer of `product`, the `index`th, the `slot`th of its buffers,
// with `channels` channels over its data window, set to 0, for `what`, the
// name an error gives it. Its path, under the task's, is unique per product
// and slot.
std::expected<std::unique_ptr<RenderBuffer>, core::Error> CreateBuffer(
    const RenderProduct& product, std::size_t index, std::size_t slot,
    std::uint32_t channels, std::string_view what) {
  auto buffer = std::make_unique<RenderBuffer>(TaskPath().AppendChild(
      pxr::TfToken(std::format("product{}_{}", index, slot))));
  if (!buffer->Allocate(
          pxr::GfVec3i(product.window.width(), product.window.height(), 1),
          FloatFormat(channels), false)) {
    return std::unexpected(
        core::Error(core::ErrorCode::kInternal,
                    std::format("{}: no render buffer of {} channels for {}",
                                product.file, channels, what)));
  }
  return buffer;
}

// The render buffers of `product`, the `index`th, those of `layout`, its
// layout, set to 0: those of its vars, named after them, then those of the
// inputs of its denoise it has no var of, named after their AOVs.
std::expected<ProductBuffers, core::Error> CreateBuffers(
    const RenderProduct& product, const render::BufferLayout& layout,
    std::size_t index) {
  ProductBuffers buffers;
  buffers.reserve(layout.slots.size());
  for (const render::BufferSlot& slot : layout.slots) {
    const std::size_t position = buffers.size();
    auto buffer = CreateBuffer(product, index, position, slot.channels,
                               position < product.vars.size()
                                   ? product.vars.at(position).name
                                   : AovName(slot.source).GetString());
    if (!buffer.has_value()) {
      return std::unexpected(std::move(buffer.error()));
    }
    buffers.push_back(*std::move(buffer));
  }
  return buffers;
}

// The AOV bindings of `buffers`, those CreateBuffers gives `layout`, by the
// names AovName gives their sources.
pxr::HdRenderPassAovBindingVector BindingsOf(const render::BufferLayout& layout,
                                             const ProductBuffers& buffers) {
  pxr::HdRenderPassAovBindingVector bindings;
  bindings.reserve(buffers.size());
  for (const auto& [slot, buffer] : std::views::zip(layout.slots, buffers)) {
    pxr::HdRenderPassAovBinding& binding = bindings.emplace_back();
    binding.aovName = AovName(slot.source);
    binding.renderBuffer = buffer.get();
    binding.renderBufferId = buffer->GetId();
  }
  return bindings;
}

// `product` as its progress follows it: its windows, its samples per
// pixel and the vars its devices render, in the order of its buffers, which
// is its film's.
ProgressProduct ProgressProductOf(const RenderProduct& product) {
  ProgressProduct out{
      .file = product.file,
      .resolution = product.resolution,
      .data_origin = {product.window.x_min, product.window.y_min},
      .data_size = {product.window.width(), product.window.height()},
      .samples_per_pixel = product.samples_per_pixel,
      .vars = {},
  };
  const render::BufferLayout layout = render::LayoutOf(product);
  for (std::size_t slot = 0; slot < layout.slots.size(); ++slot) {
    const render::BufferSlot& buffer = layout.slots.at(slot);
    if (!RenderedSourceOf(AovName(buffer.source)).has_value()) {
      continue;
    }
    out.vars.push_back({
        .name = slot < product.vars.size() ? product.vars.at(slot).name
                                           : AovName(buffer.source).GetString(),
        .channels = buffer.channels,
    });
  }
  return out;
}

// The feed of the `index`th product, `product`, among `passes`', if any:
// none without `passes`. Fails with kInvalidArgument when `passes` has no
// such product.
std::expected<device::PassFeed * UMBRA_NULLABLE, core::Error> FeedOf(
    device::ProductPasses* UMBRA_NULLABLE passes, std::size_t index,
    const RenderProduct& product) {
  if (passes == nullptr) {
    return nullptr;
  }
  device::PassFeed* const UMBRA_NULLABLE feed = passes->FeedOf(index);
  if (feed == nullptr) {
    return std::unexpected(core::Error(
        core::ErrorCode::kInvalidArgument,
        std::format("render product {} has no passes: the frame was "
                    "announced with fewer products",
                    product.file)));
  }
  return feed;
}

}  // namespace

RenderTask::RenderTask(RenderDelegate& delegate, pxr::SdfPath settings,
                       render::DenoiseDevice denoise_device,
                       Display* UMBRA_NULLABLE display,
                       device::ProductPasses* UMBRA_NULLABLE passes)
    : pxr::HdTask(TaskPath()),
      delegate_(&delegate),
      settings_(std::move(settings)),
      denoise_device_(std::move(denoise_device)),
      display_(display),
      passes_(passes) {}

void RenderTask::Sync(pxr::HdSceneDelegate* UMBRA_NULLABLE /*delegate*/,
                      pxr::HdTaskContext* /*context*/,
                      pxr::HdDirtyBits* dirty_bits) {
  // The sprims (the render settings, the cameras, the lights) are synced
  // before the tasks, and the rprims after.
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
  // CommitResources ran between the syncs and the execution of the tasks.
  std::optional<std::expected<Committed, core::Error>> committed =
      delegate_->TakeCommitted();
  if (!committed.has_value()) {
    result_ = std::unexpected(core::Error(core::ErrorCode::kInternal,
                                          "Hydra did not commit the prims"));
    return;
  }
  if (!committed->has_value()) {
    result_ = std::unexpected(std::move(committed->error()));
    return;
  }
  if (frame_ == nullptr) {
    result_ = std::unexpected(core::Error(core::ErrorCode::kInternal,
                                          "the render task has no frame"));
    return;
  }
  Committed& taken = **committed;
  frame_->Adopt(std::move(taken.settings), taken.frame,
                std::move(taken.changes));
  result_ = Begin(*frame_).transform(
      [&taken] { return std::move(taken.description); });
}

const pxr::TfTokenVector& RenderTask::GetRenderTags() const {
  return render_tags_;
}

std::optional<std::expected<std::string, core::Error>>
RenderTask::TakeResult() {
  return std::exchange(result_, std::nullopt);
}

std::expected<render::Denoiser * UMBRA_NULLABLE, core::Error>
RenderTask::DenoiserOf(const RenderProduct& product) {
  // Whoever hands out the passes folds the films and denoises them.
  if (passes_ != nullptr || !HasVar(product, RenderVarSource::kDenoisedColor)) {
    return nullptr;
  }
  if (denoiser_ == nullptr) {
    auto created = render::Denoiser::Create(denoise_device_);
    if (!created.has_value()) {
      return std::unexpected(std::move(created.error()));
    }
    denoiser_ = *std::move(created);
  }
  return denoiser_.get();
}

bool RenderTask::IsStopRequested() const {
  return control_ != nullptr && control_->requested() != RunStop::kNone;
}

void RenderTask::BeginProgress(FrameInProgress& frame) {
  const std::vector<RenderProduct>& products = frame.settings().products;
  std::vector<ProgressProduct> progress;
  progress.reserve(products.size());
  for (const RenderProduct& product : products) {
    progress.push_back(ProgressProductOf(product));
  }
  frame.BeginProgress(std::move(progress));
}

std::expected<void, core::Error> RenderTask::Begin(FrameInProgress& frame) {
  if (index_ == nullptr) {
    return std::unexpected(core::Error(core::ErrorCode::kInternal,
                                       "the render task was not prepared"));
  }
  MakeRoom(frame, *index_);
  BeginProgress(frame);
  if (IsStopRequested()) {
    return {};
  }
  auto renders = PrepareAll(frame);
  if (!renders.has_value()) {
    return std::unexpected(std::move(renders.error()));
  }
  if (!pipeline_.has_value()) {
    pipeline_.emplace(delegate_->devices(), control_);
  }
  if (commit_ == FrameCommit::kWhenAsked) {
    frame.Hold(*pipeline_, *std::move(renders));
  } else {
    frame.HandTo(*pipeline_, *std::move(renders));
  }
  return {};
}

std::expected<FrameEnd, core::Error> RenderTask::FinishOldest(
    FrameInProgress& frame) {
  if (!frame.IsHanded() || !pipeline_.has_value()) {
    return FrameEnd::kStopped;
  }
  const auto rendered = pipeline_->FinishOldest();
  // A device's error comes first; the passes' results are taken either
  // way, so that none is left behind.
  auto finished = FirstResultOf(frame.products());
  // A product stopped, or never started, leaves the frame cut short.
  const bool cut_short =
      std::ranges::any_of(frame.products(), [](const FrameProduct& product) {
        return product.end == ProductEnd::kStopped ||
               product.end == ProductEnd::kNotStarted;
      });
  if (!rendered.has_value()) {
    return std::unexpected(rendered.error());
  }
  if (!finished.has_value()) {
    return std::unexpected(std::move(finished.error()));
  }
  // A frame every product of which rendered whole is written, even when
  // the run was asked to stop as it ended.
  return cut_short && IsStopRequested() ? FrameEnd::kStopped
                                        : FrameEnd::kRendered;
}

void RenderTask::MakeRoom(FrameInProgress& frame,
                          pxr::HdRenderIndex& render_index) {
  const std::vector<RenderProduct>& products = frame.settings().products;
  std::vector<render::ProductStatistics>& statistics =
      frame.statistics().products;
  statistics.assign(products.size(), render::ProductStatistics());
  for (const auto& [product, figures] : std::views::zip(products, statistics)) {
    figures.file = product.file;
  }
  // Its collection is Hydra's formality: the devices render what the commit
  // gave them.
  std::vector<FrameProduct> made(products.size());
  for (FrameProduct& product : made) {
    product.pass =
        std::static_pointer_cast<RenderPass>(delegate_->CreateRenderPass(
            &render_index, pxr::HdRprimCollection(
                               pxr::HdTokens->geometry,
                               pxr::HdReprSelector(pxr::HdReprTokens->hull))));
  }
  frame.products() = std::move(made);
}

std::expected<std::vector<ProductRender>, core::Error> RenderTask::PrepareAll(
    FrameInProgress& frame) {
  const std::size_t products = frame.products().size();
  std::vector<ProductRender> renders;
  renders.reserve(products);
  for (std::size_t index = 0; index < products; ++index) {
    if (auto prepared = Prepare(frame, index); !prepared.has_value()) {
      return std::unexpected(std::move(prepared.error()));
    }
    const ProductRender* UMBRA_NULLABLE const render =
        frame.products().at(index).pass->render();
    if (render == nullptr) {
      return std::unexpected(core::Error(core::ErrorCode::kInternal,
                                         "the render pass prepared nothing"));
    }
    renders.push_back(*render);
  }
  return renders;
}

std::expected<void, core::Error> RenderTask::FirstResultOf(
    std::span<const FrameProduct> products) {
  std::expected<void, core::Error> first;
  for (const FrameProduct& product : products) {
    auto result = product.pass->TakeResult();
    if (first.has_value() && !result.has_value()) {
      first = std::move(result);
    }
  }
  return first;
}

std::expected<void, core::Error> RenderTask::Bind(FrameProduct& into,
                                                  const RenderProduct& product,
                                                  std::size_t index) {
  const render::BufferLayout layout = render::LayoutOf(product);
  auto buffers = CreateBuffers(product, layout, index);
  if (!buffers.has_value()) {
    return std::unexpected(std::move(buffers.error()));
  }
  into.buffers = *std::move(buffers);
  into.state = std::make_shared<pxr::HdRenderPassState>();
  into.state->SetAovBindings(BindingsOf(layout, into.buffers));
  return {};
}

std::expected<void, core::Error> RenderTask::Prepare(FrameInProgress& frame,
                                                     std::size_t index) {
  const RenderProduct& product = frame.settings().products.at(index);
  FrameProduct& into = frame.products().at(index);
  if (auto bound = Bind(into, product, index); !bound.has_value()) {
    return bound;
  }
  const auto denoiser = DenoiserOf(product);
  if (!denoiser.has_value()) {
    return std::unexpected(denoiser.error());
  }
  const auto feed = FeedOf(passes_, index, product);
  if (!feed.has_value()) {
    return std::unexpected(feed.error());
  }
  RenderPass& pass = *into.pass;
  pass.SetProduct(product, frame.parameters(),
                  frame.statistics().products.at(index), *denoiser, display_);
  pass.SetTracking({
      .progress = frame.progress(),
      .index = index,
      .resumed = resumed_ != nullptr && index < resumed_->products.size()
                     ? &resumed_->products.at(index)
                     : nullptr,
      .passes = passes_,
      .feed = *feed,
  });
  pass.Execute(into.state, render_tags_);
  if (pass.render() != nullptr) {
    return {};
  }
  auto result = pass.TakeResult();
  if (result.has_value()) {
    return std::unexpected(core::Error(core::ErrorCode::kInternal,
                                       "the render pass prepared nothing"));
  }
  return result;
}

}  // namespace umbra::delegate::internal
