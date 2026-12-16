// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render pass prepares one render product, and finishes it once the
// devices have rendered it (see src/delegate/frame_render.h for how they
// render a frame's products).
//
// 1. Execute reads the pass state's AOV bindings (HdRenderPassAovBinding):
//    the buffers of the product's vars come first, in its order, then those
//    of the denoise's inputs it has no var of. Each binding whose render var
//    a device renders becomes a film var.
// 2. It prepares the product's render: the frame parameters, with the
//    frame's shutter, the film's layout, a pass counter fed by the
//    product's feed, the counter every device takes its passes from, one
//    host film and one run per device, and the copy request through which
//    a partial film asks the devices to hand their films over: each hands
//    its film over into its host film between two batches when asked, and
//    after its last batch. It gives the ProductPasses the partial films
//    made of those host films (ProductPasses::Rendering), whose schedule
//    the frame parameters carry to the devices.
// 3. Start, on the thread of the first device to reach the product, begins
//    its phase, whose line waits, and has the counter count into it.
// 4. Show, once the products before it are finished, shows the phase's
//    line.
// 5. Finish, once every device has returned from the product: a product
//    never started, or failed, is left as it is. Otherwise the phase ends
//    as the last device returned, at the passes the devices rendered when
//    the product was stopped, and keeps its time, as its ProgressPhase
//    measured it, in the product's statistics; so does each device's
//    passes, time and waits for passes, which a debug line gives with its
//    share of the product's passes, whole percentages that add up to 100
//    (include/umbra/core/apportion.h), and each batch, which a trace line
//    gives, all written after the render, never from it. The last partial
//    film goes as the prepared render does (ProductPasses::Finished).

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
// `frame`, rendering `vars` and asked to hand their films over through
// `copies`: the frame's are per settings, and the product's own camera, image,
// motion blur, depth of field and samples replace them.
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

// The seats of a whole percentage, which the devices' shares of a
// product's passes are rounded to.
constexpr std::uint64_t kPercent = 100;

// The element of `items` at `index`, which is within it.
template <typename T>
T& At(std::span<T> items, std::size_t index) {
  return items.subspan(index, 1).front();
}

// The pixels of `product`'s data window.
std::uint64_t PixelsOf(const RenderProduct& product) {
  return static_cast<std::uint64_t>(product.window.width()) *
         static_cast<std::uint64_t>(product.window.height());
}

// Whether the devices record their batches: only when trace lines exist,
// in a debug build, and the device component's are shown. Otherwise each
// device's log keeps no record, only its counts.
bool ShouldRecordBatches() {
#ifdef NDEBUG
  return false;
#else
  return core::IsLogEnabled(core::LogComponent::kDevice,
                            core::LogLevel::kTrace);
#endif
}

// The passes of a product `devices` rendered.
std::uint32_t RenderedPasses(
    std::span<const render::DeviceRenderStatistics> devices) {
  std::uint32_t rendered = 0;
  for (const render::DeviceRenderStatistics& device : devices) {
    rendered += device.passes;
  }
  return rendered;
}

// The time of a batch of `log`, the mean over them; zero without any.
render::PhaseTime MeanBatchTime(const device::BatchLog& log) {
  return log.batches() > 0 ? render::PhaseTime(log.time()) / log.batches()
                           : render::PhaseTime{};
}

// The part of `render`'s product of each of `devices`, from its run, in
// the devices' order: the passes its log counted, since its films went in
// partial films, emptied as each went. Logs each at debug, with its share
// of the product's passes, then each batch it recorded at trace.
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

// One run for each of `devices` devices rendering a product of `passes`
// passes, made before any device renders: each log sized for one batch per
// pass, the most a device can render, when the batches are recorded, and
// for none otherwise. Each device allocates its log's records itself, in
// its own memory, as its render starts.
std::vector<DeviceRun> RunsOf(std::size_t devices, std::uint32_t passes) {
  std::vector<DeviceRun> runs(devices);
  if (ShouldRecordBatches()) {
    for (DeviceRun& run : runs) {
      run.batches = device::BatchLog(passes);
    }
  }
  return runs;
}

// How the plane of a var whose devices render `source` folds, as
// kRenderVars gives it.
device::FoldKind FoldOf(device::VarSource source) {
  for (const render::RenderVarTraits& var : render::kRenderVars) {
    if (var.rendered == source) {
      return var.fold;
    }
  }
  return device::FoldKind::kMean;
}

// The vars a product's devices render among `bindings`, each with its
// buffer's pixels and its fold kind: those of its vars and of its
// denoise's inputs that a device renders.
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

// A product's render, from Execute to Finish: what the devices read and
// write, and the partial films made of their films. It never moves, since
// the frame parameters, the render and the partial films view its members.
struct RenderPass::Prepared {
  // The render of `pass`'s product, as SetProduct gave it, into the buffers
  // of `bindings`, on its devices, from `source`. The product and the frame
  // parameters of its settings must be set.
  Prepared(const RenderPass& pass,
           const pxr::HdRenderPassAovBindingVector& bindings,
           const ProductSource& source)
      : passes(pass.product_->samples_per_pixel, *source.feed),
        product_passes(source.passes),
        index(source.index),
        rendered(RenderedVarsOf(bindings)),
        films(pass.devices_.size()),
        runs(RunsOf(pass.devices_.size(), passes.count())),
        render{
            .frame = &frame,
            .passes = &passes,
            .films = films,
            .runs = runs,
        },
        frame(FrameOf(*pass.product_, *pass.frame_, rendered, copies)),
        partial(render.films, layout, rendered, copies),
        // The devices plan the same layout; without one, for too many vars,
        // they all fail, and nothing goes.
        layout(device::PlanFilm(frame).value_or(device::FilmLayout())) {
    // The devices swap and zero into their films, which go to whoever
    // handed out the passes as partial films.
    frame.partial_films = &product_passes->Rendering(index, partial);
  }

  // The last of the partial films goes, as nothing renders into the films
  // any more.
  ~Prepared() { product_passes->Finished(index); }

  Prepared(const Prepared&) = delete;
  Prepared& operator=(const Prepared&) = delete;
  Prepared(Prepared&&) = delete;
  Prepared& operator=(Prepared&&) = delete;

  // The members are in the order that packs them best; each is built from
  // those before it, but for the pointers the render and the partial films
  // keep to the frame parameters and the film's layout, read only once the
  // product renders.
  //
  // The counter its devices take its passes from, fed by its feed.
  device::PassCounter passes;
  // Where the product's partial films go, and its index there.
  device::ProductPasses* product_passes;
  std::size_t index;
  // The vars the devices render, over their buffers.
  std::vector<device::FilmVar> rendered;
  // What the partial films ask the devices to hand their films over with:
  // no device hands its film over between two batches unless it is raised.
  device::CopyRequest copies;
  // One film, one run per device, in their order.
  std::vector<device::HostFilm> films;
  std::vector<DeviceRun> runs;
  // What the devices render.
  ProductRender render;
  // The product's frame parameters.
  device::FrameParameters frame;
  // The partial films made of the devices' films.
  device::PartialFilms partial;
  // The render's phase, from the product's start on its first device.
  std::optional<core::ProgressPhase> phase;
  // How its films lay out its vars.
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
  // Destroyed as Finish returns, once nothing views it any more: the last
  // partial film goes then.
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
  // A product a failure stopped ends at the passes its devices rendered,
  // not at its samples per pixel.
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
