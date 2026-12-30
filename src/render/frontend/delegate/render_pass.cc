// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render pass prepares one render product, and finishes it once the
// devices have rendered it.
// include/umbra/render/frontend/delegate/render_pass.h explains the pass and
// its buffers. include/umbra/device/pipeline/frame_render.h says how the
// devices render a frame's products.
//
// 1. Execute reads which render buffer belongs to which quantity, from the
//    bindings that the render task made (HdRenderPassAovBinding). The buffers
//    of the product's vars come first, in the vars' order. Then come those that
//    only removing the noise needs. A binding whose quantity a device renders
//    becomes a film var.
// 2. Execute prepares what the devices need:
//    a. the frame parameters, with the frame's shutter, and the layout of the
//       film;
//    b. the counter that every device takes its passes from. The product's feed
//       gives it the passes;
//    c. one host film and one run for each device. A host film is the memory
//       that a device hands its film over into
//       (include/umbra/contract/film/host_film.h). It reuses the memory of the
//       same product in the frame before, once that frame is done with it
//       (contract::film::FilmCarry);
//    d. the copy request. A partial film raises it to ask the devices for their
//       films. Each device hands its film over between two batches when asked,
//       and after its last batch.
//    Execute then gives the ProductPasses the partial films made of these host
//    films (ProductPasses::Rendering). The frame parameters carry their
//    schedule to the devices.
// 3. Start runs on the thread of the first device that reaches the product. It
//    begins the product's phase, and has the counter count into it. The phase's
//    line does not show yet.
// 4. Show shows that line, once the products before are finished.
// 5. Finish runs once every device has returned from the product. It leaves a
//    product that was never started, or that failed, as it is. For any other:
//    a. The phase ends at the time that the last device returned. A product
//       that was stopped ends at the passes that the devices rendered.
//    b. The product's statistics keep the phase's time, as its ProgressPhase
//       measured it.
//    c. They also keep each device's passes, time and waits for passes. A debug
//       line gives each device's share of the passes, in whole percentages that
//       add up to 100 (include/umbra/base/quantity/apportion.h). A trace line
//       gives each batch.
//    d. All of this is written after the render, never from it.
//    Then the prepared render is destroyed. That sends the last partial film
//    (ProductPasses::Finished). Nothing reads the host films any more after it,
//    so they give their memory to the next frame of the product.

#include "umbra/render/frontend/delegate/render_pass.h"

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

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/apportion.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/film/film_carry.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/zone_pixels.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/contract/product/film_schedule.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/render_vars.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/device/pipeline/frame_render.h"
#include "umbra/render/frontend/delegate/render_settings.h"

namespace umbra::render::frontend::delegate {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The frame parameters of `product`, with the number, the shutter and the image
// tile order of `frame`. The devices render `vars`, and are asked to hand their
// films over through `copies`. The frame's parameters are per settings. The
// product's own camera, image, motion blur, depth of field and samples replace
// them.
contract::product::FrameParameters FrameOf(
    const RenderProduct& product,
    const contract::product::FrameParameters& frame,
    std::span<const contract::product::FilmVar> vars,
    const contract::product::CopyRequest& copies) {
  return {
      .number = frame.number,
      .shutter = frame.shutter,
      .camera = product.camera,
      .image = contract::product::ImageOf(product),
      .image_tile_order = frame.image_tile_order,
      .motion_blur = product.motion_blur,
      .depth_of_field = product.depth_of_field,
      .samples_per_pixel = product.samples_per_pixel,
      .vars = vars,
      .copies = &copies,
  };
}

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
  return base::diagnostic::IsLogEnabled(base::diagnostic::LogComponent::kDevice,
                                        base::diagnostic::LogLevel::kTrace);
#endif
}

// The passes of a product that `devices` rendered.
base::quantity::PassCount RenderedPasses(
    std::span<const contract::metric::DeviceRenderStatistics> devices) {
  base::quantity::PassCount rendered;
  for (const contract::metric::DeviceRenderStatistics& device : devices) {
    rendered += device.passes;
  }
  return rendered;
}

// The mean time of a batch of `log`. It is zero without any batch.
contract::metric::PhaseTime MeanBatchTime(const contract::pass::BatchLog& log) {
  return log.batches() > base::quantity::BatchCount()
             ? contract::metric::PhaseTime(log.time()) / log.batches().Value()
             : contract::metric::PhaseTime{};
}

// The part of `render`'s product that each of `devices` rendered, in the
// devices' order. Each part comes from the device's run: the passes that its
// log counted. The device films cannot give it, because each partial film
// emptied them as it went. Each device's part is logged at debug, with its
// share of the product's passes. Then each batch it recorded is logged at
// trace.
std::vector<contract::metric::DeviceRenderStatistics> DevicesOf(
    std::span<device::pipeline::Device* const> devices,
    const device::pipeline::ProductRender& render,
    const RenderProduct& product) {
  std::vector<contract::metric::DeviceRenderStatistics> counted;
  counted.reserve(devices.size());
  std::vector<std::uint64_t> passes;
  passes.reserve(devices.size());
  for (std::size_t index = 0; index < devices.size(); ++index) {
    const device::pipeline::DeviceRun& run = At(render.runs, index);
    counted.push_back({
        .name = std::string(At(devices, index)->name()),
        .passes = run.batches.passes(),
        .batches = run.batches.batches(),
        .batch_time = MeanBatchTime(run.batches),
        .time = run.time,
        .waiting = run.batches.waited(),
        .dropped_samples = run.batches.dropped(),
        .rays = run.batches.rays(),
    });
    passes.push_back(counted.back().passes.Value());
  }
  const std::vector<std::uint64_t> hundredths = base::quantity::Apportion(
      passes, RenderedPasses(counted).Value(), base::quantity::kHundredths);
  for (std::size_t index = 0; index < counted.size(); ++index) {
    const contract::metric::DeviceRenderStatistics& device =
        At(std::span(counted), index);
    UMBRA_LOG_DEBUG(
        kDevice, "render {} {}: {} passes ({:.0}) in {}", product.file,
        device.name, base::diagnostic::FormatCount(device.passes.Value()),
        base::quantity::FromHundredths(At(std::span(hundredths), index)),
        base::diagnostic::FormatDuration(device.time));
    for (const contract::pass::BatchRecord& batch :
         At(render.runs, index).batches.records()) {
      UMBRA_LOG_TRACE(
          kDevice, "render {} {}: batch from pass {}, {} {} in {}",
          product.file, device.name, batch.first, batch.passes,
          batch.passes == base::quantity::PassCount(1) ? "pass" : "passes",
          base::diagnostic::FormatDuration(batch.time));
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
std::vector<device::pipeline::DeviceRun> RunsOf(
    std::span<device::pipeline::Device* const> devices,
    base::quantity::PassCount passes) {
  std::vector<device::pipeline::DeviceRun> runs(devices.size());
  for (std::size_t index = 0; index < runs.size(); ++index) {
    device::pipeline::DeviceRun& run = runs.at(index);
    if (ShouldRecordBatches()) {
      // A batch holds at least one pass.
      run.batches =
          contract::pass::BatchLog(base::quantity::BatchCount(passes.Value()));
    }
    run.batches.CountWaitsIn(devices.subspan(index).front()->waits());
  }
  return runs;
}

// How the plane of a var whose devices render `source` folds. kRenderVars
// gives it.
contract::product::FoldKind FoldOf(contract::product::VarSource source) {
  for (const contract::product::RenderVarTraits& var :
       contract::product::kRenderVars) {
    if (var.rendered == source) {
      return var.fold;
    }
  }
  return contract::product::FoldKind::kMean;
}

// The vars among `bindings` that a product's devices render, each with its
// buffer's pixels and its fold kind. They are the product's vars and denoise
// inputs that a device renders.
std::vector<contract::product::FilmVar> RenderedVarsOf(
    const pxr::HdRenderPassAovBindingVector& bindings) {
  std::vector<contract::product::FilmVar> rendered;
  for (const pxr::HdRenderPassAovBinding& binding : bindings) {
    auto* const buffer = dynamic_cast<RenderBuffer*>(binding.renderBuffer);
    if (buffer == nullptr) {
      continue;
    }
    if (const std::optional<contract::product::VarSource> source =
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
    // NOLINTNEXTLINE(custom-umbra-bool-parameter): Hydra's interface.
    bool multi_sampled) {
  const base::quantity::ChannelCount channels(
      static_cast<std::uint32_t>(pxr::HdGetComponentCount(format)));
  const base::math::Vector2i<base::math::Raster> size(dimensions.x,
                                                      dimensions.y);
  // FloatFormat round-trips only a float32 format of 1 to 4 channels.
  if (multi_sampled || dimensions.z != 1 || size.x() < 0 || size.y() < 0 ||
      FloatFormat(channels) != format) {
    return false;
  }
  size_ = size;
  channels_ = channels;
  format_ = format;
  pixels_.assign(static_cast<std::size_t>(size.x()) *
                     static_cast<std::size_t>(size.y()) * channels.Value(),
                 0.0F);
  return true;
}

unsigned int RenderBuffer::GetWidth() const {
  return static_cast<unsigned int>(size_.x());
}

unsigned int RenderBuffer::GetHeight() const {
  return static_cast<unsigned int>(size_.y());
}

// NOLINTNEXTLINE(custom-umbra-unit-geometry): Hydra's interface, in pixels.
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
  size_ = {};
  channels_ = {};
  format_ = pxr::HdFormatInvalid;
}

std::optional<contract::product::VarSource> RenderedSourceOf(
    const pxr::TfToken& name) {
  for (const contract::product::RenderVarTraits& var :
       contract::product::kRenderVars) {
    if (AovName(var.source) == name) {
      return var.rendered;
    }
  }
  return std::nullopt;
}

pxr::HdFormat FloatFormat(base::quantity::ChannelCount channels) {
  switch (channels.Value()) {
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
    names.reserve(contract::product::kRenderVars.size());
    for (const contract::product::RenderVarTraits& var :
         contract::product::kRenderVars) {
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
        carry(pass.carry_),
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
        partial(render.films, layout, tiles, rendered, copies),
        // The devices plan the same layout. Without one, for too many vars,
        // they all fail, and no film goes.
        layout(contract::film::PlanFilm(frame).value_or(
            contract::film::FilmLayout())),
        tiles(frame.image.window, frame.image_tile_order) {
    // The devices swap and zero into their host films. The films go as
    // partial films to whoever handed out the passes.
    frame.partial_films = &product_passes->Rendering(index, partial);
    passes.ExpectDevices(base::quantity::DeviceCount(
        static_cast<std::uint32_t>(pass.devices_.size())));
    carry->Begin(index, films);
  }

  // The last of the partial films goes, because nothing renders into the
  // films any more. Once it is sent, nothing reads the films either, and
  // they give their memory up.
  ~Prepared() {
    product_passes->Finished(index);
    carry->End(index, films);
  }

  Prepared(const Prepared&) = delete;
  Prepared& operator=(const Prepared&) = delete;
  Prepared(Prepared&&) = delete;
  Prepared& operator=(Prepared&&) = delete;

  // The members are in the order that packs them best. Each is built from
  // those before it. The exceptions are the pointers that the render and the
  // partial films keep to the frame parameters, the film's layout and the
  // image tiles. Those are read only once the product renders.
  //
  // The counter that the devices take the passes from, fed by the feed.
  contract::pass::ImageTileCounter passes;
  // Where the product's partial films go, and the product's index there.
  contract::pass::ProductPasses* product_passes;
  // What carries the host films' memory to the next frame of the product.
  contract::film::FilmCarry* carry;
  base::quantity::ProductIndex index;
  // The vars that the devices render, over their buffers.
  std::vector<contract::product::FilmVar> rendered;
  // The request through which the partial films ask the devices to hand
  // their films over. No device hands its film over between two batches
  // unless the request is raised.
  contract::product::CopyRequest copies;
  // One host film and one run per device, in the devices' order.
  std::vector<contract::film::HostFilm> films;
  std::vector<device::pipeline::DeviceRun> runs;
  // What the devices render.
  device::pipeline::ProductRender render;
  // The product's frame parameters.
  contract::product::FrameParameters frame;
  // The partial films made of the device films.
  contract::pass::PartialFilms partial;
  // The render's phase, from the product's start on its first device.
  std::optional<base::diagnostic::ProgressPhase> phase;
  // How the films lay out the vars.
  contract::film::FilmLayout layout;
  // The product's image tiles, as the coordinator node numbers them. A
  // partial film goes as the pixels of the image tiles of its zones.
  contract::film::FilmImageTiles tiles;
};

RenderPass::RenderPass(pxr::HdRenderIndex* index,
                       const pxr::HdRprimCollection& collection,
                       std::span<device::pipeline::Device* const> devices,
                       contract::film::FilmCarry& carry)
    : pxr::HdRenderPass(index, collection), devices_(devices), carry_(&carry) {}

RenderPass::~RenderPass() = default;

void RenderPass::SetProduct(const RenderProduct& product,
                            const contract::product::FrameParameters& frame,
                            contract::metric::ProductStatistics& statistics,
                            ProductSource source) {
  product_ = &product;
  frame_ = &frame;
  statistics_ = &statistics;
  source_ = source;
}

const device::pipeline::ProductRender* UMBRA_NULLABLE
RenderPass::render() const {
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
                         prepared.frame.samples_per_pixel.Value(),
                         base::diagnostic::ProgressRate::kShown,
                         base::diagnostic::ProgressLine::kLater);
  prepared.passes.SetProgress(*prepared.phase);
}

void RenderPass::Show() {
  if (prepared_ != nullptr && prepared_->phase.has_value()) {
    prepared_->phase->ShowLine();
  }
}

void RenderPass::Finish(device::pipeline::ProductEnd end,
                        std::chrono::steady_clock::time_point returned) {
  if (prepared_ == nullptr) {
    return;
  }
  // The render is destroyed as Finish returns, once nothing views it any
  // more. The last partial film goes then.
  const std::unique_ptr<Prepared> prepared = std::move(prepared_);
  if (end != device::pipeline::ProductEnd::kFailed &&
      end != device::pipeline::ProductEnd::kNotStarted) {
    Conclude(*prepared, end, returned);
  }
}

void RenderPass::Conclude(Prepared& prepared, device::pipeline::ProductEnd end,
                          std::chrono::steady_clock::time_point returned) {
  const RenderProduct& product = *product_;
  const device::pipeline::ProductRender& render = prepared.render;
  if (!prepared.phase.has_value()) {
    result_ = std::unexpected(
        Error(ErrorCode::kInternal,
              std::format("{} rendered without starting", product.file)));
    return;
  }
  const std::uint64_t pixels = PixelsOf(product);
  std::vector<contract::metric::DeviceRenderStatistics> devices =
      DevicesOf(devices_, render, product);
  base::diagnostic::ProgressPhase& phase = *prepared.phase;
  // A product that a failure stopped ends at the passes its devices
  // rendered, not at its samples per pixel.
  if (end == device::pipeline::ProductEnd::kStopped) {
    phase.SetTotal(RenderedPasses(devices).Value());
  }
  statistics_->render = {
      .time = phase.FinishAt(returned, {{.value = pixels, .noun = "pixels"}}),
      .samples_per_pixel = base::quantity::SamplesIn(render.passes->count()),
      .pixels = base::quantity::PixelCount(pixels),
      .devices = std::move(devices),
  };
}

}  // namespace umbra::render::frontend::delegate
