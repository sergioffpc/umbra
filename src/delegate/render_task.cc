// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the render task syncs and renders a frame.
//
// 1. Sync reads the render tags of the settings' purposes, then has the
//    delegate choose the shutter, then the dicing view over it, then place
//    the lights over it.
// 2. Prepare keeps the render index.
// 3. Execute, after the commit, returns at once if the commit failed (the
//    session reports its error); otherwise it renders.
// 4. Render creates a render pass for each product index not seen before;
//    then, for each product in turn, Bind compares the product's buffer
//    layout with the one its buffers were made for, and makes new buffers,
//    set to 0, and a new pass state binding them only when it differs;
//    the denoiser is created on the first product that needs it; and the
//    product's pass renders into the bound buffers, keeping its figures in
//    the product's statistics. The first product that fails stops the
//    frame, and so does a run asked to stop, before each product.
// 5. With a progress, Render first tells it the frame's products, each with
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
#include <string_view>
#include <utility>
#include <vector>

#include "buffer_layout.h"
#include "denoiser.h"
#include "frame_progress.h"
#include "hydra.h"
#include "render_pass.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/frame_statistics.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/delegate/session.h"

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
    const RenderProduct& product, const BufferLayout& layout,
    std::size_t index) {
  ProductBuffers buffers;
  buffers.reserve(layout.slots.size());
  for (const BufferSlot& slot : layout.slots) {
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
pxr::HdRenderPassAovBindingVector BindingsOf(const BufferLayout& layout,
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
  const BufferLayout layout = LayoutOf(product);
  for (std::size_t slot = 0; slot < layout.slots.size(); ++slot) {
    const BufferSlot& buffer = layout.slots.at(slot);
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

}  // namespace

RenderTask::RenderTask(RenderDelegate& delegate, pxr::SdfPath settings,
                       DenoiseDevice denoise_device,
                       FrameStatistics& statistics,
                       Display* UMBRA_NULLABLE display)
    : pxr::HdTask(TaskPath()),
      delegate_(&delegate),
      settings_(std::move(settings)),
      denoise_device_(std::move(denoise_device)),
      statistics_(&statistics),
      display_(display) {}

void RenderTask::SetTracking(FrameProgress* UMBRA_NULLABLE progress,
                             const RunControl* UMBRA_NULLABLE control) {
  progress_ = progress;
  control_ = control;
}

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
  const Committed* const UMBRA_NULLABLE committed = delegate_->PeekCommitted();
  if (committed == nullptr) {
    result_ = std::nullopt;
    return;
  }
  result_ = Render(*committed);
}

const pxr::TfTokenVector& RenderTask::GetRenderTags() const {
  return render_tags_;
}

std::optional<std::expected<FrameEnd, core::Error>> RenderTask::TakeResult() {
  return std::exchange(result_, std::nullopt);
}

std::expected<Denoiser * UMBRA_NULLABLE, core::Error> RenderTask::DenoiserOf(
    const RenderProduct& product) {
  if (!HasVar(product, RenderVarSource::kDenoisedColor)) {
    return nullptr;
  }
  if (denoiser_ == nullptr) {
    auto created = Denoiser::Create(denoise_device_);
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

void RenderTask::BeginFrame(const Committed& committed) {
  if (progress_ == nullptr) {
    return;
  }
  std::vector<ProgressProduct> products;
  products.reserve(committed.settings.products.size());
  for (const RenderProduct& product : committed.settings.products) {
    products.push_back(ProgressProductOf(product));
  }
  progress_->BeginFrame(frame_, std::move(products));
}

std::expected<FrameEnd, core::Error> RenderTask::Render(
    const Committed& committed) {
  if (index_ == nullptr) {
    return std::unexpected(core::Error(core::ErrorCode::kInternal,
                                       "the render task was not prepared"));
  }
  pxr::HdRenderIndex& render_index = *index_;
  const std::vector<RenderProduct>& products = committed.settings.products;
  buffers_.resize(products.size());
  layouts_.resize(products.size());
  states_.resize(products.size());
  statistics_->products.assign(products.size(), ProductStatistics());
  for (const auto& [product, statistics] :
       std::views::zip(products, statistics_->products)) {
    statistics.file = product.file;
  }
  // The passes of earlier frames are kept; only a product index not seen
  // before gets a new one. Its collection is Hydra's formality: the devices
  // render what the commit gave them.
  while (passes_.size() < products.size()) {
    passes_.push_back(
        std::static_pointer_cast<RenderPass>(delegate_->CreateRenderPass(
            &render_index, pxr::HdRprimCollection(
                               pxr::HdTokens->geometry,
                               pxr::HdReprSelector(pxr::HdReprTokens->hull)))));
  }
  BeginFrame(committed);
  for (std::size_t index = 0; index < products.size(); ++index) {
    if (IsStopRequested()) {
      return FrameEnd::kStopped;
    }
    if (auto rendered = RenderOne(committed, index); !rendered.has_value()) {
      return std::unexpected(std::move(rendered.error()));
    }
  }
  return IsStopRequested() ? FrameEnd::kStopped : FrameEnd::kRendered;
}

std::expected<void, core::Error> RenderTask::Bind(const RenderProduct& product,
                                                  std::size_t index) {
  BufferLayout layout = LayoutOf(product);
  std::shared_ptr<pxr::HdRenderPassState>& state = states_.at(index);
  // Same layout: the buffers fit, and keep the last frame's pixels until the
  // devices render over them.
  if (state != nullptr && layout == layouts_.at(index)) {
    return {};
  }
  auto buffers = CreateBuffers(product, layout, index);
  if (!buffers.has_value()) {
    return std::unexpected(std::move(buffers.error()));
  }
  buffers_.at(index) = *std::move(buffers);
  layouts_.at(index) = std::move(layout);
  state = std::make_shared<pxr::HdRenderPassState>();
  state->SetAovBindings(BindingsOf(layouts_.at(index), buffers_.at(index)));
  return {};
}

std::expected<void, core::Error> RenderTask::RenderOne(
    const Committed& committed, std::size_t index) {
  const RenderProduct& product = committed.settings.products.at(index);
  if (auto bound = Bind(product, index); !bound.has_value()) {
    return bound;
  }
  const auto denoiser = DenoiserOf(product);
  if (!denoiser.has_value()) {
    return std::unexpected(denoiser.error());
  }
  RenderPass& pass = *passes_.at(index);
  pass.SetProduct(product, committed.frame, statistics_->products.at(index),
                  *denoiser, display_);
  pass.SetTracking({
      .progress = progress_,
      .index = index,
      .control = control_,
      .resumed = resumed_ != nullptr && index < resumed_->products.size()
                     ? &resumed_->products.at(index)
                     : nullptr,
  });
  pass.Execute(states_.at(index), render_tags_);
  return pass.TakeResult();
}

}  // namespace umbra::delegate::internal
