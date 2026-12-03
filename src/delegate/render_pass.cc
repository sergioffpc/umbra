// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render pass prepares one render product, and finishes it once the
// devices have rendered it (see src/delegate/frame_render.h for how they
// render the products of two frames at once).
//
// 1. Execute reads the pass state's AOV bindings (HdRenderPassAovBinding):
//    the buffers of the product's vars come first, in its order, then those
//    of the denoise's inputs it has no var of. Each binding whose render var
//    a device renders becomes a film var; each of the product's vars, a var
//    the display shows; the denoise's inputs and outputs are found by
//    their bindings' aovName.
// 2. It prepares the product's render: the frame parameters, with the
//    frame's shutter, the film's layout, a pass counter of the product's
//    samples per pixel, the counter every device takes its passes from, one
//    host film per device, which the device hands its film to, and one run
//    and one watch per device, and the copy request through which a display
//    or a checkpoint asks the devices for copies of their films: each copies
//    its film into its host film between two batches when asked, and after
//    its last batch. A resumed product also gets its checkpoint's film, as
//    one more device's that is done.
// 3. Start, on the thread of the first device to reach the product, begins
//    its phase, whose line waits, and has the counter count into it; with
//    a progress, tells it the product renders, from its films.
// 4. Show, once the products before it are finished, shows the phase's
//    line and, with a display, starts a host thread of the display's own
//    that asks the devices for copies of their films every 250 ms, merges
//    the copies into the render buffers and shows the whole window.
// 5. Finish, once every device has returned from the product: a product
//    never started is left as it is; a failed one fails its phase and its
//    progress. Otherwise a counter left with passes never taken, unless
//    stopped, means no device could render, which fails the pass. The
//    phase ends as the last device returned, and the merge, a phase with no
//    line, merges the host films into the render buffers, in the devices'
//    order, and shows them once more. Each phase keeps its time, as its
//    ProgressPhase measured it, in the product's statistics; so does each
//    device's passes and time, which a debug line gives with its share of
//    the product's passes, and each batch, which a trace line gives, all
//    written after the render, never from it. The progress, if any, is told
//    the passes the merge took in.
// 6. If the product has a denoised var, and its counter was not stopped,
//    the color is denoised from the albedo and the normal into the first
//    such buffer, which is copied into the others; the display is updated
//    once more, whole.
//
// Sources:
// - Michel L. Balinski and H. Peyton Young, "Fair Representation: Meeting
//   the Ideal of One Man, One Vote", Yale University Press, 1982;
//   Hamilton's method, of largest remainders, which rounds the devices'
//   shares of a product's passes in their debug lines to whole
//   percentages adding up to 100, a tie going to the earlier device.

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

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "device_lines.h"
#include "frame_progress.h"
#include "frame_render.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/core/thread_setup.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/delegate/session.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/image.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/device/product_passes.h"
#include "umbra/device/worker_figures.h"
#include "umbra/render/denoiser.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/render_vars.h"

namespace umbra::delegate::internal {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The frame parameters of `product`, with the shutter of `frame`, rendering
// `vars` and asking for copies of their films through `copies`: the frame's
// are per settings, and the product's own camera, image, motion blur, depth
// of field and samples replace them.
device::FrameParameters FrameOf(const RenderProduct& product,
                                const device::FrameParameters& frame,
                                std::span<const device::FilmVar> vars,
                                const device::CopyRequest& copies) {
  return {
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

// How often a display's thread asks for copies of the devices' films,
// merges them and shows the whole window: often enough to watch the noise
// clear, rarely enough that copying and merging every pixel of every film
// costs little beside the render.
constexpr std::chrono::milliseconds kDisplayInterval{250};

// What a merge reads and writes: the devices' films, in their order, and
// the render buffers of the vars they render.
struct FilmMerge {
  // One per device, in the order of the render's devices.
  std::span<const device::HostFilm> films;
  // How each film lays out its planes.
  const device::FilmLayout* layout;
  // The vars, in the order of the planes, with their render buffers.
  std::span<const device::FilmVar> vars;
};

// What a display shows of a product while it renders: the product and its
// vars, and the merge that fills their render buffers.
struct DisplayFeed {
  // The display; null when the render has none, and nothing is shown.
  Display* UMBRA_NULLABLE display;
  // The product, and every one of its vars, in its order.
  const RenderProduct* product;
  std::span<const RenderedVar> vars;
  // The devices' films, which they copy when the display asks.
  FilmMerge merge;
  // What the display asks the devices for copies of their films with.
  device::CopyRequest* copies;
};

// Shows `feed`'s product on `display` while the devices render, until `stop`
// is requested: it asks the devices for copies of their films, and every
// kDisplayInterval merges the copies into the render buffers, shows the
// whole window, once any pass is rendered, and asks again. A device answers
// after the batch it is rendering, so a device whose batches are shorter
// than the interval copies while the thread sleeps, rather than wait on the
// lock of a film it merges. The render pass
// merges and shows the last films, and ends the display.
void Feed(const std::stop_token& stop, Display& display,
          const DisplayFeed& feed) {
  // Every host thread of the render is configured the same (see
  // include/umbra/core/thread_setup.h).
  core::ConfigureThread("display");
  display.Begin(*feed.product, feed.vars);
  const FilmMerge& merge = feed.merge;
  // An interruptible sleep: it wakes when the interval passes, or at once
  // when the devices are done.
  std::mutex mutex;
  std::condition_variable_any wake;
  std::unique_lock lock(mutex);
  while (!stop.stop_requested()) {
    feed.copies->Raise(device::CopyAsker::kDisplay);
    wake.wait_for(lock, stop, kDisplayInterval, [] { return false; });
    if (stop.stop_requested()) {
      break;
    }
    if (device::MergeFilms(merge.films, *merge.layout, merge.vars) > 0) {
      display.Update(feed.product->window);
    }
  }
}

// The names of `devices`, for an error: "cpu0, cpu1".
std::string Names(std::span<device::Device* const> devices) {
  std::string names;
  for (const device::Device* device : devices) {
    names += names.empty() ? std::string(device->name())
                           : std::format(", {}", device->name());
  }
  return names;
}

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
// device's log is empty, and records nothing.
bool ShouldRecordBatches() {
#ifdef NDEBUG
  return false;
#else
  return core::IsLogEnabled(core::LogComponent::kDevice,
                            core::LogLevel::kTrace);
#endif
}

// The passes of a product rendered so far: `held`, those of its resumed
// checkpoint, and those its `devices` rendered.
std::uint64_t RenderedPasses(
    std::uint64_t held,
    std::span<const render::DeviceRenderStatistics> devices) {
  std::uint64_t rendered = held;
  for (const render::DeviceRenderStatistics& device : devices) {
    rendered += device.passes;
  }
  return rendered;
}

// The passes `film` averages, read under its lock.
std::uint64_t PassesOf(const device::HostFilm& film) {
  std::uint64_t passes = 0;
  film.Read([&passes](const device::FilmView& view) { passes = view.passes; });
  return passes;
}

// Each of `parts`, which add up to `whole`, as a whole percentage of it,
// the percentages adding up to 100: each is rounded down, and the points
// left go one each to the parts that lost the most in the rounding
// (Hamilton's method; see the sources above), so that the lines of the
// parts sum as they do.
std::vector<std::uint64_t> PercentagesOf(std::span<const std::uint64_t> parts,
                                         std::uint64_t whole) {
  constexpr std::uint64_t kHundred = 100;
  std::vector<std::uint64_t> percentages(parts.size(), 0);
  if (whole == 0) {
    return percentages;
  }
  // What each part loses in the rounding down, in hundredths of `whole`.
  const auto remainder = [&parts, whole](std::size_t index) {
    return At(parts, index) * kHundred % whole;
  };
  std::vector<std::size_t> order(parts.size());
  std::uint64_t given = 0;
  for (std::size_t index = 0; index < parts.size(); ++index) {
    At(std::span(percentages), index) = At(parts, index) * kHundred / whole;
    given += At(std::span(percentages), index);
    At(std::span(order), index) = index;
  }
  std::ranges::stable_sort(order,
                           [&remainder](std::size_t left, std::size_t right) {
                             return remainder(left) > remainder(right);
                           });
  for (const std::size_t index : order) {
    if (given >= kHundred || remainder(index) == 0) {
      break;
    }
    ++At(std::span(percentages), index);
    ++given;
  }
  return percentages;
}

// The passes the `index`th device of `render` rendered: its film's, or, on
// a render node, whose devices' films went in partial films, emptied as
// each went, those its log counted.
std::uint64_t RenderedPassesOf(const ProductRender& render, std::size_t index) {
  return render.passes->IsFed() ? At(render.runs, index).batches.passes()
                                : PassesOf(At(render.films, index));
}

// The part of `render`'s product of each of `devices` the frame statistics
// list by name (see IsListedByName), from its film and its run, in the
// devices' order; logs each at debug, with its share of the product's
// passes, then each batch it recorded at trace.
std::vector<render::DeviceRenderStatistics> DevicesOf(
    std::span<device::Device* const> devices, const ProductRender& render,
    const RenderProduct& product) {
  std::vector<render::DeviceRenderStatistics> counted;
  counted.reserve(devices.size());
  std::vector<std::uint64_t> passes;
  passes.reserve(devices.size());
  std::vector<std::size_t> indices;
  indices.reserve(devices.size());
  for (std::size_t index = 0; index < devices.size(); ++index) {
    if (!IsListedByName(*At(devices, index))) {
      continue;
    }
    indices.push_back(index);
    const DeviceRun& run = At(render.runs, index);
    counted.push_back({
        .name = std::string(At(devices, index)->name()),
        .passes = RenderedPassesOf(render, index),
        .time = run.time,
        .waiting = run.batches.waited(),
    });
    passes.push_back(counted.back().passes);
  }
  const std::vector<std::uint64_t> shares =
      PercentagesOf(passes, render.passes->count());
  for (std::size_t index = 0; index < counted.size(); ++index) {
    const render::DeviceRenderStatistics& device =
        At(std::span(counted), index);
    const DeviceRun& run = At(render.runs, At(std::span(indices), index));
    UMBRA_LOG_DEBUG(kDevice, "render {} {}: {} passes ({}%) in {}",
                    product.file, device.name, core::FormatCount(device.passes),
                    At(std::span(shares), index),
                    core::FormatDuration(device.time));
    for (const device::BatchRecord& batch : run.batches.records()) {
      UMBRA_LOG_TRACE(kDevice, "render {} {}: batch from pass {}, {} {} in {}",
                      product.file, device.name, batch.first, batch.passes,
                      batch.passes == 1 ? "pass" : "passes",
                      core::FormatDuration(batch.time));
    }
  }
  return counted;
}

// The remote workers' parts of `render`'s product, in the devices' order,
// as each device's thread read them; logs each at debug.
std::vector<device::WorkerFigures> WorkersOf(const ProductRender& render,
                                             const RenderProduct& product) {
  std::vector<device::WorkerFigures> workers;
  for (const DeviceRun& run : render.runs) {
    std::ranges::copy(run.workers, std::back_inserter(workers));
  }
  for (const device::WorkerFigures& worker : workers) {
    UMBRA_LOG_DEBUG(kDevice, "{}",
                    internal::WorkerRenderLine(product.file, worker));
  }
  return workers;
}

// Counts into `statistics` the films of `films` a merge takes in, and the
// bytes they hold: a film of no pass, which MergeFilms leaves out, is not
// counted.
void CountFilms(std::span<const device::HostFilm> films,
                render::MergeStatistics& statistics) {
  const auto count = [&statistics](const device::FilmView& view) {
    if (view.passes > 0) {
      ++statistics.films;
      statistics.bytes += view.means.size_bytes();
    }
  };
  for (const device::HostFilm& film : films) {
    film.Read(count);
  }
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

// Merges `feed`'s films into the render buffers, in the devices' order, and
// shows them on its display, if any, as a phase with no line; adds the
// passes merged to `ranges`, and gives its time, and the films merged and
// their bytes, which it logs at debug.
render::MergeStatistics Merge(const DisplayFeed& feed,
                              device::PassRanges& ranges) {
  const FilmMerge& merge = feed.merge;
  core::ProgressPhase phase(std::format("Merging {}", feed.product->file),
                            "films", merge.films.size(),
                            core::ProgressRate::kHidden,
                            core::ProgressLine::kNone);
  device::MergeFilms(merge.films, *merge.layout, merge.vars, &ranges);
  if (feed.display != nullptr) {
    feed.display->Update(feed.product->window);
  }
  render::MergeStatistics statistics{
      .time = phase.Finish(),
      .films = 0,
      .bytes = 0,
  };
  // Counted after the phase, so that its time is the merge's alone.
  CountFilms(merge.films, statistics);
  UMBRA_LOG_DEBUG(kDevice, "merge {}: {} {}, {}, {}", feed.product->file,
                  statistics.films, statistics.films == 1 ? "film" : "films",
                  core::FormatBytes(statistics.bytes),
                  core::FormatDuration(statistics.time));
  return statistics;
}

// Sets each of `watches` to whether a checkpoint waits for the copy of the
// device of `devices` in its place: whether that device answers a copy
// request (device::Device::CanCopyOnRequest).
void WatchDevices(std::span<device::Device* const> devices,
                  std::span<DeviceWatch> watches) {
  for (const auto& [watch, device] : std::views::zip(watches, devices)) {
    watch.wait = device->CanCopyOnRequest() ? DeviceWait::kAwaited
                                            : DeviceWait::kSkipped;
  }
}

// Checks that `resumed`, a product of a checkpoint, is `product`, rendered
// with `frame` into films laid out as `layout`: the same file, samples per
// pixel and data window, and a var for each plane, of its channels. Fails
// with kInvalidArgument, naming the product, when it is not: the scene
// changed in a way the run's identity does not tell.
std::expected<void, Error> CheckResumed(const CheckpointProduct& resumed,
                                        const RenderProduct& product,
                                        const device::FrameParameters& frame,
                                        const device::FilmLayout& layout) {
  const std::array<std::int32_t, 2> size{
      product.window.x_end - product.window.x_min,
      product.window.y_end - product.window.y_min,
  };
  bool matches = resumed.file == product.file &&
                 resumed.samples_per_pixel == frame.samples_per_pixel &&
                 resumed.data_size == size &&
                 resumed.vars.size() == layout.count;
  for (const auto& [var, plane] :
       std::views::zip(resumed.vars, layout.Planes())) {
    matches = matches && var.channels == plane.channels &&
              var.means.size() == static_cast<std::size_t>(size.at(0)) *
                                      static_cast<std::size_t>(size.at(1)) *
                                      plane.channels;
  }
  if (!matches) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("the checkpoint's product {} is not the scene's: its file, "
                    "samples, data window or vars changed",
                    product.file)));
  }
  return {};
}

// Writes the film of `resumed`, a product of a checkpoint, into `film`,
// laid out as `layout`: each var's means into its plane, as holding the
// passes of its ranges. Fails as CheckResumed does.
std::expected<void, Error> WriteResumed(const CheckpointProduct& resumed,
                                        const RenderProduct& product,
                                        const device::FrameParameters& frame,
                                        const device::FilmLayout& layout,
                                        device::HostFilm& film) {
  if (auto checked = CheckResumed(resumed, product, frame, layout);
      !checked.has_value()) {
    return checked;
  }
  return film.Write(layout.floats, resumed.ranges, [&](std::span<float> into) {
    for (const auto& [var, plane] :
         std::views::zip(resumed.vars, layout.Planes())) {
      std::ranges::copy(var.means, into.subspan(plane.offset).begin());
    }
    return std::expected<void, Error>();
  });
}

// The render buffers a denoise reads and writes among `bindings`: the first
// of each input render var, and every one of denoised.
DenoiseBuffers DenoiseBuffersOf(
    const pxr::HdRenderPassAovBindingVector& bindings) {
  static const pxr::TfToken kColor = AovName(RenderVarSource::kColor);
  static const pxr::TfToken kAlbedo = AovName(RenderVarSource::kAlbedo);
  static const pxr::TfToken kNormal = AovName(RenderVarSource::kNormal);
  static const pxr::TfToken kDenoised =
      AovName(RenderVarSource::kDenoisedColor);
  DenoiseBuffers buffers;
  for (const pxr::HdRenderPassAovBinding& binding : bindings) {
    auto* const buffer = dynamic_cast<RenderBuffer*>(binding.renderBuffer);
    if (buffer == nullptr) {
      continue;
    }
    const pxr::TfToken& name = binding.aovName;
    if (name == kDenoised) {
      buffers.outputs.push_back(buffer);
    } else if (name == kColor && buffers.color == nullptr) {
      buffers.color = buffer;
    } else if (name == kAlbedo && buffers.albedo == nullptr) {
      buffers.albedo = buffer;
    } else if (name == kNormal && buffers.normal == nullptr) {
      buffers.normal = buffer;
    }
  }
  return buffers;
}

// The vars a product's devices render, and those a display shows.
struct BoundVars {
  // Those of the render vars a device renders, the product's and the denoise's
  // inputs, each with its buffer's pixels.
  std::vector<device::FilmVar> rendered;
  // The product's vars, every one, in its order.
  std::vector<RenderedVar> shown;
};

// The vars of `product` bound by `bindings`: the first bindings are those of
// its vars, in its order; those after them, the inputs of its denoise, no
// file holds, and no display shows.
BoundVars BoundVarsOf(const RenderProduct& product,
                      const pxr::HdRenderPassAovBindingVector& bindings) {
  BoundVars bound;
  for (std::size_t index = 0; index < bindings.size(); ++index) {
    const pxr::HdRenderPassAovBinding& binding = bindings.at(index);
    auto* const buffer = dynamic_cast<RenderBuffer*>(binding.renderBuffer);
    if (buffer == nullptr) {
      continue;
    }
    if (index < product.vars.size()) {
      bound.shown.push_back(
          {.var = &product.vars.at(index), .pixels = buffer->pixels()});
    }
    if (const std::optional<device::VarSource> source =
            RenderedSourceOf(binding.aovName)) {
      bound.rendered.push_back({
          .source = *source,
          .pixels = buffer->pixels(),
          .channels = buffer->channels(),
      });
    }
  }
  return bound;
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

namespace {

// The pass counter of a product of `frame` followed as `tracking` says: of
// the passes of its feed, if it has one; else of every pass, or of those
// its resumed checkpoint, if any, does not hold. It counts into the
// product's phase once the product starts (PassCounter::SetProgress).
device::PassCounter CounterOf(const device::FrameParameters& frame,
                              const ProductTracking& tracking) {
  if (tracking.feed != nullptr) {
    return {frame.samples_per_pixel, *tracking.feed};
  }
  return tracking.resumed == nullptr
             ? device::PassCounter(frame.samples_per_pixel)
             : device::PassCounter(frame.samples_per_pixel,
                                   tracking.resumed->ranges, nullptr);
}

// How many films a product of `devices` devices merges: one per device,
// then a resumed product's checkpoint's, if `resumed`, which a merge and a
// checkpoint read as one more device's that is done.
std::size_t FilmCount(std::size_t devices,
                      const CheckpointProduct* UMBRA_NULLABLE resumed) {
  return devices + (resumed != nullptr ? 1 : 0);
}

}  // namespace

// A product's render, from Execute to Finish: what the devices read and
// write, and what the pass shows and merges. It never moves, since the
// frame parameters, the render and the display's feed view its members.
struct RenderPass::Prepared {
  // The render of `pass`'s product, as SetProduct and SetTracking gave
  // it, into the buffers of `bindings`, on its devices. The product and
  // the frame parameters of its settings must be set.
  Prepared(const RenderPass& pass,
           const pxr::HdRenderPassAovBindingVector& bindings)
      : bound(BoundVarsOf(*pass.product_, bindings)),
        denoise(DenoiseBuffersOf(bindings)),
        copies(pass.tracking_.progress != nullptr
                   ? &pass.tracking_.progress->answers()
                   : nullptr),
        frame(FrameOf(*pass.product_, *pass.frame_, bound.rendered, copies)),
        // The devices plan the same layout; without one, for too many vars,
        // they all fail, and nothing is merged.
        layout(device::PlanFilm(frame).value_or(device::FilmLayout())),
        passes(CounterOf(frame, pass.tracking_)),
        films(FilmCount(pass.devices_.size(), pass.tracking_.resumed)),
        watches(films.size()),
        runs(RunsOf(pass.devices_.size(), passes.count())),
        held(pass.tracking_.resumed != nullptr
                 ? pass.tracking_.resumed->ranges.passes()
                 : 0),
        feed{
            .display = pass.display_,
            .product = pass.product_,
            .vars = bound.shown,
            .merge =
                {
                    .films = films,
                    .layout = &layout,
                    .vars = bound.rendered,
                },
            .copies = &copies,
        },
        render{
            .frame = &frame,
            .passes = &passes,
            .films = std::span(films).first(pass.devices_.size()),
            .runs = runs,
            .watches = std::span(watches).first(pass.devices_.size()),
        },
        product_passes(pass.tracking_.passes),
        index(pass.tracking_.index) {
    if (product_passes == nullptr) {
      return;
    }
    // On a render node, the devices swap and zero into their films, which
    // go to whoever handed out the passes as partial films.
    partial.emplace(render.films, layout, bound.rendered, copies);
    frame.partial_films = &product_passes->Rendering(index, *partial);
  }

  // On a render node, the last of the partial films goes, as nothing
  // renders into the films any more.
  ~Prepared() {
    if (product_passes != nullptr && partial.has_value()) {
      product_passes->Finished(index);
    }
  }

  Prepared(const Prepared&) = delete;
  Prepared& operator=(const Prepared&) = delete;
  Prepared(Prepared&&) = delete;
  Prepared& operator=(Prepared&&) = delete;

  // The vars the devices render and those a display shows, and the
  // buffers the denoise reads and writes.
  BoundVars bound;
  DenoiseBuffers denoise;
  // What the display and a checkpoint ask the devices for copies of their
  // films with: no device copies its film between two batches unless one
  // of them raises it. The answers ring the bell of the progress of the
  // product's frame, which a checkpoint waits on.
  device::CopyRequest copies;
  // The product's frame parameters, and how its films lay out its vars.
  device::FrameParameters frame;
  device::FilmLayout layout;
  // The counter its devices take its passes from.
  device::PassCounter passes;
  // One film, one watch per device, in their order, then a resumed
  // product's checkpoint's.
  std::vector<device::HostFilm> films;
  std::vector<DeviceWatch> watches;
  // One run per device, in their order.
  std::vector<DeviceRun> runs;
  // The passes the checkpoint's film holds, which no device renders.
  std::uint64_t held;
  // What the display shows, and what the devices render.
  DisplayFeed feed;
  ProductRender render;
  // The render's phase, from the product's start on its first device.
  std::optional<core::ProgressPhase> phase;
  // Whether the display shows the product.
  enum class Shown : std::uint8_t { kNo, kOnDisplay };
  Shown displayed = Shown::kNo;
  // Where the product's passes come from and its partial films go, and
  // its index there: null for a local render.
  device::ProductPasses* UMBRA_NULLABLE product_passes;
  std::size_t index;
  // On a render node, the partial films made of the devices' films; none
  // for a local render.
  std::optional<device::PartialFilms> partial;
  // The display's thread, while the product renders: destroyed first, so
  // it stops before what it reads.
  std::optional<std::jthread> display_thread;
};

RenderPass::RenderPass(pxr::HdRenderIndex* index,
                       const pxr::HdRprimCollection& collection,
                       std::span<device::Device* const> devices)
    : pxr::HdRenderPass(index, collection), devices_(devices) {}

RenderPass::~RenderPass() = default;

void RenderPass::SetProduct(const RenderProduct& product,
                            const device::FrameParameters& frame,
                            render::ProductStatistics& statistics,
                            render::Denoiser* UMBRA_NULLABLE denoiser,
                            Display* UMBRA_NULLABLE display) {
  product_ = &product;
  frame_ = &frame;
  statistics_ = &statistics;
  denoiser_ = denoiser;
  display_ = display;
}

void RenderPass::SetTracking(ProductTracking tracking) { tracking_ = tracking; }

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
  if (product_ == nullptr || frame_ == nullptr || statistics_ == nullptr) {
    result_ = std::unexpected(
        Error(ErrorCode::kInternal, "the render pass has no product"));
    return;
  }
  auto prepared = std::make_unique<Prepared>(*this, state->GetAovBindings());
  if (auto started = StartFilms(*prepared); !started.has_value()) {
    result_ = std::unexpected(std::move(started.error()));
    return;
  }
  prepared_ = std::move(prepared);
}

std::expected<void, Error> RenderPass::StartFilms(Prepared& prepared) const {
  WatchDevices(devices_, std::span(prepared.watches).first(devices_.size()));
  if (tracking_.resumed == nullptr || prepared.films.empty() ||
      prepared.watches.empty()) {
    return {};
  }
  // No device renders into it: a checkpoint takes it as it is.
  prepared.watches.back().begun.store(true, std::memory_order_release);
  prepared.watches.back().done.store(true, std::memory_order_release);
  return WriteResumed(*tracking_.resumed, *product_, prepared.frame,
                      prepared.layout, prepared.films.back());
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
  if (tracking_.progress != nullptr) {
    tracking_.progress->BeginProduct(tracking_.index,
                                     {
                                         .films = prepared.films,
                                         .layout = &prepared.layout,
                                         .copies = &prepared.copies,
                                         .devices = prepared.watches,
                                     });
  }
}

void RenderPass::Show() {
  if (prepared_ == nullptr) {
    return;
  }
  Prepared& prepared = *prepared_;
  if (prepared.phase.has_value()) {
    prepared.phase->ShowLine();
  }
  if (display_ != nullptr) {
    prepared.displayed = Prepared::Shown::kOnDisplay;
    prepared.display_thread.emplace(Feed, std::ref(*display_),
                                    std::cref(prepared.feed));
  }
}

void RenderPass::Finish(ProductEnd end,
                        std::chrono::steady_clock::time_point returned) {
  if (prepared_ == nullptr) {
    return;
  }
  // Destroyed as Finish returns, once nothing views it any more.
  const std::unique_ptr<Prepared> prepared = std::move(prepared_);
  prepared->display_thread.reset();
  const std::expected<void, Error> result = Conclude(*prepared, end, returned);
  if (prepared->displayed == Prepared::Shown::kOnDisplay &&
      display_ != nullptr) {
    if (end == ProductEnd::kRendered && result.has_value() &&
        !prepared->denoise.outputs.empty()) {
      display_->Update(product_->window);
    }
    display_->End();
  }
  result_ = std::move(result);
}

std::expected<void, Error> RenderPass::Conclude(
    Prepared& prepared, ProductEnd end,
    std::chrono::steady_clock::time_point returned) {
  if (end == ProductEnd::kFailed) {
    EndTracking(std::unexpected(Error(ErrorCode::kInternal, "failed")),
                prepared.bound.rendered);
    return {};
  }
  if (end == ProductEnd::kNotStarted) {
    return {};
  }
  const auto merged = Merge(prepared, end, returned);
  EndTracking(merged, prepared.bound.rendered);
  if (merged.has_value() && tracking_.passes != nullptr) {
    // Whoever handed out the passes folds the partial films and denoises
    // the film; the last partial film goes as `prepared` does.
    return {};
  }
  // A product whose counter was stopped holds fewer passes than it asks
  // for, and is not written: denoising it would be wasted.
  return merged.and_then([&](const device::PassRanges& /*ranges*/) {
    return end == ProductEnd::kStopped ? std::expected<void, Error>()
                                       : Denoise(prepared.denoise);
  });
}

std::expected<device::PassRanges, Error> RenderPass::Merge(
    Prepared& prepared, ProductEnd end,
    std::chrono::steady_clock::time_point returned) {
  const RenderProduct& product = *product_;
  const ProductRender& render = prepared.render;
  // Every device returned, yet passes were left of a counter neither
  // stopped nor fed: none of them takes passes of this product.
  if (end == ProductEnd::kRendered && tracking_.feed == nullptr &&
      render.passes->taken() < render.passes->count()) {
    return std::unexpected(Error(
        ErrorCode::kUnavailable,
        std::format("no device rendered '{}': {} {} no passes", product.file,
                    Names(devices_), devices_.size() == 1 ? "takes" : "take")));
  }
  const std::uint64_t pixels = PixelsOf(product);
  std::vector<render::DeviceRenderStatistics> devices =
      DevicesOf(devices_, render, product);
  if (!prepared.phase.has_value()) {
    return std::unexpected(
        Error(ErrorCode::kInternal,
              std::format("{} rendered without starting", product.file)));
  }
  core::ProgressPhase& phase = *prepared.phase;
  // A product the run stopped ends at the passes its devices rendered, not
  // at its samples per pixel.
  if (end == ProductEnd::kStopped) {
    phase.SetTotal(RenderedPasses(prepared.held, devices));
  }
  statistics_->render = {
      .time = phase.FinishAt(returned, {{.value = pixels, .noun = "pixels"}}),
      .samples_per_pixel = render.passes->count(),
      .pixels = pixels,
      .devices = std::move(devices),
      .workers = WorkersOf(render, product),
  };
  device::PassRanges ranges;
  // On a render node, the films go as partial films, merged by whoever
  // handed out the passes.
  if (tracking_.passes == nullptr) {
    statistics_->merge = internal::Merge(prepared.feed, ranges);
  }
  return ranges;
}

void RenderPass::EndTracking(
    const std::expected<device::PassRanges, Error>& merged,
    std::span<const device::FilmVar> vars) const {
  if (tracking_.progress == nullptr) {
    return;
  }
  std::vector<std::span<const float>> buffers;
  buffers.reserve(vars.size());
  for (const device::FilmVar& var : vars) {
    buffers.emplace_back(var.pixels);
  }
  tracking_.progress->EndProduct(
      tracking_.index,
      merged.has_value() ? std::optional(*merged) : std::nullopt,
      std::move(buffers));
}

std::expected<void, Error> RenderPass::Denoise(const DenoiseBuffers& buffers) {
  if (buffers.outputs.empty()) {
    return {};
  }
  if (product_ == nullptr || statistics_ == nullptr || denoiser_ == nullptr ||
      buffers.color == nullptr || buffers.albedo == nullptr ||
      buffers.normal == nullptr) {
    return std::unexpected(
        Error(ErrorCode::kInternal,
              "the render pass has no denoiser or no buffer to denoise"));
  }
  const RenderProduct& product = *product_;
  const std::uint64_t pixels = PixelsOf(product);
  // The phase ends, failed, before the error is reported.
  core::ProgressPhase phase(std::format("Denoising {}", product.file), "pixels",
                            pixels);
  RenderBuffer& output = *buffers.outputs.front();
  if (auto denoised = denoiser_->Denoise(
          {
              .width = product.window.width(),
              .height = product.window.height(),
              .color = buffers.color->pixels(),
              .albedo = buffers.albedo->pixels(),
              .normal = buffers.normal->pixels(),
              .output = output.pixels(),
          },
          phase);
      !denoised.has_value()) {
    return std::unexpected(
        Error(denoised.error().code(),
              std::format("{}: {}", product.file, denoised.error().message())));
  }
  // The other denoised vars copy the first: one image, denoised once.
  for (RenderBuffer* const other : buffers.outputs | std::views::drop(1)) {
    std::ranges::copy(output.pixels(), other->pixels().begin());
  }
  statistics_->denoise.emplace(phase.Finish(), pixels,
                               std::string(denoiser_->device()));
  return {};
}

}  // namespace umbra::delegate::internal
