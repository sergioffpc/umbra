// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A render pass prepares one render product here, and finishes it once the
// devices have rendered it. src/delegate/frame_render.h says how the devices
// render a frame's products.
//
// 1. Execute reads the pass state's AOV bindings (HdRenderPassAovBinding).
//    The buffers of the product's vars come first, in the vars' order. Then
//    come those of the denoise inputs that the product has no var of. Each
//    binding whose render var a device renders becomes a film var.
// 2. Execute prepares the product's render:
//    a. the frame parameters, with the frame's shutter, and the film's
//       layout;
//    b. a pass counter fed by the product's feed, which every device takes
//       its passes from;
//    c. one host film and one run per device;
//    d. the copy request, through which a partial film asks the devices to
//       hand their device films over. Each device hands its film over into
//       its host film between two batches when asked, and after its last
//       batch.
//    Execute gives the ProductPasses the partial films made of those host
//    films (ProductPasses::Rendering). The frame parameters carry their
//    schedule to the devices.
// 3. Start runs on the thread of the first device to reach the product. It
//    begins the product's phase, whose line waits, and has the counter count
//    into the phase.
// 4. Show shows the phase's line, once the products before are finished.
// 5. Finish runs once every device has returned from the product. It leaves
//    a product never started, or failed, as it is. Otherwise:
//    a. The phase ends when the last device returned. A stopped product
//       ends at the passes that the devices rendered.
//    b. The product's statistics keep the phase's time, as its
//       ProgressPhase measured it.
//    c. They also keep each device's passes, time and waits for passes. A
//       debug line gives each device's share of the product's passes, in
//       whole percentages that add up to 100 (include/umbra/core/apportion.h).
//       A trace line gives each batch.
//    d. All of this is written after the render, never from it.
//    The last partial film goes as the prepared render is destroyed
//    (ProductPasses::Finished).

#include "render_pass.h"

#include <pxr/base/gf/vec3i.h>
#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/renderPass.h>
#include <pxr/imaging/hd/renderPassState.h>
#include <pxr/imaging/hd/rprimCollection.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/usd/sdf/path.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "frame_render.h"
#include "umbra/core/apportion.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/device.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/image.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/product_passes.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/render_vars.h"

namespace umbra::delegate::internal {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The frame parameters of `product`, with the number and the shutter of
// `frame`. The devices render `vars`, and are asked to hand their films over
// through `copies`. The frame's parameters are per settings. The product's
// own camera, image, motion blur, depth of field and samples replace them.
device::FrameParameters FrameOf(const RenderProduct& product,
                                const device::FrameParameters& frame,
                                std::span<const device::FilmVar> vars,
                                const device::CopyRequest& copies) {
  return {
      .number = frame.number,
      .shutter = frame.shutter,
      .camera = product.camera,
      .image = render::ImageOf(product),
      .motion_blur = product.motion_blur,
      .depth_of_field = product.depth_of_field,
      .samples_per_pixel = product.samples_per_pixel,
      .vars = vars,
      .copies = &copies,
  };
}

// The seats of a whole percentage. The devices' shares of a product's passes
// are rounded to them.
constexpr std::uint64_t kPercent = 100;

// The element of `items` at `index`, which must be within `items`.
template <typename T>
T& At(std::span<T> items, std::size_t index) {
  return items.subspan(index, 1).front();
}

// The pixels of `product`'s data window.
std::uint64_t PixelsOf(const RenderProduct& product) {
  return static_cast<std::uint64_t>(product.window.width()) *
         static_cast<std::uint64_t>(product.window.height());
}

// Whether the devices record their batches. They do only when trace lines
// exist, in a debug build, and the device component's are shown. Otherwise
// each device's log keeps no record, only its counts.
bool ShouldRecordBatches() {
#ifdef NDEBUG
  return false;
#else
  return core::IsLogEnabled(core::LogComponent::kDevice,
                            core::LogLevel::kTrace);
#endif
}

// The passes of a product that `devices` rendered.
std::uint32_t RenderedPasses(
    std::span<const render::DeviceRenderStatistics> devices) {
  std::uint32_t rendered = 0;
  for (const render::DeviceRenderStatistics& device : devices) {
    rendered += device.passes;
  }
  return rendered;
}

// The mean time of a batch of `log`. It is zero without any batch.
render::PhaseTime MeanBatchTime(const device::BatchLog& log) {
  return log.batches() > 0 ? render::PhaseTime(log.time()) / log.batches()
                           : render::PhaseTime{};
}

// The part of `render`'s product that each of `devices` rendered, in the
// devices' order. Each part comes from the device's run: the passes that its
// log counted. The device films cannot give it, because each partial film
// emptied them as it went. Each device's part is logged at debug, with its
// share of the product's passes. Then each batch it recorded is logged at
// trace.
std::vector<render::DeviceRenderStatistics> DevicesOf(
    std::span<device::Device* const> devices, const ProductRender& render,
    const RenderProduct& product) {
  std::vector<render::DeviceRenderStatistics> counted;
  counted.reserve(devices.size());
  std::vector<std::uint64_t> passes;
  passes.reserve(devices.size());
  for (std::size_t index = 0; index < devices.size(); ++index) {
    const DeviceRun& run = At(render.runs, index);
    counted.push_back({
        .name = std::string(At(devices, index)->name()),
        .passes = run.batches.passes(),
        .batches = run.batches.batches(),
        .batch_time = MeanBatchTime(run.batches),
        .time = run.time,
        .waiting = run.batches.waited(),
        .dropped_samples = run.batches.dropped(),
    });
    passes.push_back(counted.back().passes);
  }
  const std::vector<std::uint64_t> shares =
      core::Apportion(passes, RenderedPasses(counted), kPercent);
  for (std::size_t index = 0; index < counted.size(); ++index) {
    const render::DeviceRenderStatistics& device =
        At(std::span(counted), index);
    UMBRA_LOG_DEBUG(kDevice, "render {} {}: {} passes ({}%) in {}",
                    product.file, device.name, core::FormatCount(device.passes),
                    At(std::span(shares), index),
                    core::FormatDuration(device.time));
    for (const device::BatchRecord& batch :
         At(render.runs, index).batches.records()) {
      UMBRA_LOG_TRACE(kDevice, "render {} {}: batch from pass {}, {} {} in {}",
                      product.file, device.name, batch.first, batch.passes,
                      batch.passes == 1 ? "pass" : "passes",
                      core::FormatDuration(batch.time));
    }
  }
  return counted;
}

// One run for each of `devices` rendering a product of `passes` passes. The
// runs are made before any device renders. When batches are recorded, each
// log is sized for one batch per pass, the most a device can render.
// Otherwise it is sized for none. Each device allocates its log's records
// itself, in its own memory, as its render starts. Each log adds its waits
// to its device's clock, for the live progress.
std::vector<DeviceRun> RunsOf(std::span<device::Device* const> devices,
                              std::uint32_t passes) {
  std::vector<DeviceRun> runs(devices.size());
  for (std::size_t index = 0; index < runs.size(); ++index) {
    DeviceRun& run = runs.at(index);
    if (ShouldRecordBatches()) {
      run.batches = device::BatchLog(passes);
    }
    run.batches.CountWaitsIn(devices.subspan(index).front()->waits());
  }
  return runs;
}

// How the plane of a var whose devices render `source` folds. kRenderVars
// gives it.
device::FoldKind FoldOf(device::VarSource source) {
  for (const render::RenderVarTraits& var : render::kRenderVars) {
    if (var.rendered == source) {
      return var.fold;
    }
  }
  return device::FoldKind::kMean;
}

// The vars among `bindings` that a product's devices render, each with its
// buffer's pixels and its fold kind. They are the product's vars and denoise
// inputs that a device renders.
std::vector<device::FilmVar> RenderedVarsOf(
    const pxr::HdRenderPassAovBindingVector& bindings) {
  std::vector<device::FilmVar> rendered;
  for (const pxr::HdRenderPassAovBinding& binding : bindings) {
    auto* const buffer = dynamic_cast<RenderBuffer*>(binding.renderBuffer);
    if (buffer == nullptr) {
      continue;
    }
    if (const std::optional<device::VarSource> source =
            RenderedSourceOf(binding.aovName)) {
      rendered.push_back({
          .source = *source,
          .pixels = buffer->pixels(),
          .channels = buffer->channels(),
          .fold = FoldOf(*source),
      });
    }
  }
  return rendered;
}

}  // namespace

RenderBuffer::RenderBuffer(const pxr::SdfPath& buffer_id)
    : pxr::HdRenderBuffer(buffer_id) {}

bool RenderBuffer::Allocate(
    const pxr::GfVec3i& dimensions, pxr::HdFormat format,
    // NOLINTNEXTLINE(umbra-bool-parameter): Hydra's interface.
    bool multi_sampled) {
  const std::size_t components = pxr::HdGetComponentCount(format);
  const int width = dimensions.x;
  const int height = dimensions.y;
  // FloatFormat round-trips only a float32 format of 1 to 4 channels.
  if (multi_sampled || dimensions.z != 1 || width < 0 || height < 0 ||
      FloatFormat(static_cast<std::uint32_t>(components)) != format) {
    return false;
  }
  width_ = static_cast<unsigned int>(width);
  height_ = static_cast<unsigned int>(height);
  channels_ = static_cast<std::uint32_t>(components);
  format_ = format;
  pixels_.assign(static_cast<std::size_t>(width_) * height_ * channels_, 0.0F);
  return true;
}

unsigned int RenderBuffer::GetWidth() const { return width_; }

unsigned int RenderBuffer::GetHeight() const { return height_; }

// NOLINTNEXTLINE(umbra-unit-geometry): Hydra's interface, in pixels.
unsigned int RenderBuffer::GetDepth() const { return 1; }

pxr::HdFormat RenderBuffer::GetFormat() const { return format_; }

bool RenderBuffer::IsMultiSampled() const { return false; }

void* RenderBuffer::Map() { return pixels_.data(); }

void RenderBuffer::Unmap() {}

bool RenderBuffer::IsMapped() const { return true; }

void RenderBuffer::Resolve() {}

bool RenderBuffer::IsConverged() const { return true; }

void RenderBuffer::_Deallocate() {
  pixels_ = {};
  width_ = 0;
  height_ = 0;
  channels_ = 0;
  format_ = pxr::HdFormatInvalid;
}

std::optional<device::VarSource> RenderedSourceOf(const pxr::TfToken& name) {
  for (const render::RenderVarTraits& var : render::kRenderVars) {
    if (AovName(var.source) == name) {
      return var.rendered;
    }
  }
  return std::nullopt;
}

pxr::HdFormat FloatFormat(std::uint32_t channels) {
  switch (channels) {
    case 1:
      return pxr::HdFormatFloat32;
    case 2:
      return pxr::HdFormatFloat32Vec2;
    case 3:
      return pxr::HdFormatFloat32Vec3;
    case 4:
      return pxr::HdFormatFloat32Vec4;
    default:
      break;
  }
  return pxr::HdFormatInvalid;
}

pxr::TfToken AovName(RenderVarSource source) {
  static const std::vector<pxr::TfToken> kNames = [] {
    std::vector<pxr::TfToken> names;
    names.reserve(render::kRenderVars.size());
    for (const render::RenderVarTraits& var : render::kRenderVars) {
      names.emplace_back(std::string(var.name));
    }
    return names;
  }();
  return kNames.at(static_cast<std::size_t>(source));
}

// A product's render, from Execute to Finish. It holds what the devices read
// and write, and the partial films made of their films. It never moves,
// because the frame parameters, the render and the partial films view its
// members.
struct RenderPass::Prepared {
  // The render of `pass`'s product, as SetProduct gave it. It renders into
  // the buffers of `bindings`, on the pass's devices, from `source`. The
  // product and the frame parameters of its settings must be set.
  Prepared(const RenderPass& pass,
           const pxr::HdRenderPassAovBindingVector& bindings,
           const ProductSource& source)
      : passes(pass.product_->samples_per_pixel, *source.feed),
        product_passes(source.passes),
        index(source.index),
        rendered(RenderedVarsOf(bindings)),
        films(pass.devices_.size()),
        runs(RunsOf(pass.devices_, passes.count())),
        render{
            .frame = &frame,
            .passes = &passes,
            .films = films,
            .runs = runs,
        },
        frame(FrameOf(*pass.product_, *pass.frame_, rendered, copies)),
        partial(render.films, layout, rendered, copies),
        // The devices plan the same layout. Without one, for too many vars,
        // they all fail, and no film goes.
        layout(device::PlanFilm(frame).value_or(device::FilmLayout())) {
    // The devices swap and zero into their host films. The films go as
    // partial films to whoever handed out the passes.
    frame.partial_films = &product_passes->Rendering(index, partial);
  }

  // The last of the partial films goes, because nothing renders into the
  // films any more.
  ~Prepared() { product_passes->Finished(index); }

  Prepared(const Prepared&) = delete;
  Prepared& operator=(const Prepared&) = delete;
  Prepared(Prepared&&) = delete;
  Prepared& operator=(Prepared&&) = delete;

  // The members are in the order that packs them best. Each is built from
  // those before it. The exceptions are the pointers that the render and the
  // partial films keep to the frame parameters and the film's layout. Those
  // are read only once the product renders.
  //
  // The counter that the devices take the passes from, fed by the feed.
  device::PassCounter passes;
  // Where the product's partial films go, and the product's index there.
  device::ProductPasses* product_passes;
  std::size_t index;
  // The vars that the devices render, over their buffers.
  std::vector<device::FilmVar> rendered;
  // The request through which the partial films ask the devices to hand
  // their films over. No device hands its film over between two batches
  // unless the request is raised.
  device::CopyRequest copies;
  // One host film and one run per device, in the devices' order.
  std::vector<device::HostFilm> films;
  std::vector<DeviceRun> runs;
  // What the devices render.
  ProductRender render;
  // The product's frame parameters.
  device::FrameParameters frame;
  // The partial films made of the device films.
  device::PartialFilms partial;
  // The render's phase, from the product's start on its first device.
  std::optional<core::ProgressPhase> phase;
  // How the films lay out the vars.
  device::FilmLayout layout;
};

RenderPass::RenderPass(pxr::HdRenderIndex* index,
                       const pxr::HdRprimCollection& collection,
                       std::span<device::Device* const> devices)
    : pxr::HdRenderPass(index, collection), devices_(devices) {}

RenderPass::~RenderPass() = default;

void RenderPass::SetProduct(const RenderProduct& product,
                            const device::FrameParameters& frame,
                            render::ProductStatistics& statistics,
                            ProductSource source) {
  product_ = &product;
  frame_ = &frame;
  statistics_ = &statistics;
  source_ = source;
}

const ProductRender* UMBRA_NULLABLE RenderPass::render() const {
  return prepared_ != nullptr ? &prepared_->render : nullptr;
}

std::expected<void, Error> RenderPass::TakeResult() {
  return std::exchange(result_, std::nullopt)
      .value_or(std::unexpected(
          Error(ErrorCode::kInternal, "the render pass did not run")));
}

void RenderPass::_Execute(const pxr::HdRenderPassStateSharedPtr& state,
                          const pxr::TfTokenVector& /*render_tags*/) {
  prepared_.reset();
  result_.reset();
  if (product_ == nullptr || frame_ == nullptr || statistics_ == nullptr ||
      !source_.has_value()) {
    result_ = std::unexpected(
        Error(ErrorCode::kInternal, "the render pass has no product"));
    return;
  }
  prepared_ =
      std::make_unique<Prepared>(*this, state->GetAovBindings(), *source_);
  result_ = std::expected<void, Error>();
}

void RenderPass::Start() {
  if (prepared_ == nullptr || product_ == nullptr) {
    return;
  }
  Prepared& prepared = *prepared_;
  prepared.phase.emplace(std::format("Rendering {}", product_->file), "spp",
                         prepared.frame.samples_per_pixel,
                         core::ProgressRate::kShown,
                         core::ProgressLine::kLater);
  prepared.passes.SetProgress(*prepared.phase);
}

void RenderPass::Show() {
  if (prepared_ != nullptr && prepared_->phase.has_value()) {
    prepared_->phase->ShowLine();
  }
}

void RenderPass::Finish(ProductEnd end,
                        std::chrono::steady_clock::time_point returned) {
  if (prepared_ == nullptr) {
    return;
  }
  // The render is destroyed as Finish returns, once nothing views it any
  // more. The last partial film goes then.
  const std::unique_ptr<Prepared> prepared = std::move(prepared_);
  if (end != ProductEnd::kFailed && end != ProductEnd::kNotStarted) {
    Conclude(*prepared, end, returned);
  }
}

void RenderPass::Conclude(Prepared& prepared, ProductEnd end,
                          std::chrono::steady_clock::time_point returned) {
  const RenderProduct& product = *product_;
  const ProductRender& render = prepared.render;
  if (!prepared.phase.has_value()) {
    result_ = std::unexpected(
        Error(ErrorCode::kInternal,
              std::format("{} rendered without starting", product.file)));
    return;
  }
  const std::uint64_t pixels = PixelsOf(product);
  std::vector<render::DeviceRenderStatistics> devices =
      DevicesOf(devices_, render, product);
  core::ProgressPhase& phase = *prepared.phase;
  // A product that a failure stopped ends at the passes its devices
  // rendered, not at its samples per pixel.
  if (end == ProductEnd::kStopped) {
    phase.SetTotal(RenderedPasses(devices));
  }
  statistics_->render = {
      .time = phase.FinishAt(returned, {{.value = pixels, .noun = "pixels"}}),
      .samples_per_pixel = render.passes->count(),
      .pixels = pixels,
      .devices = std::move(devices),
  };
}

}  // namespace umbra::delegate::internal
