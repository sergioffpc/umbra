// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render pass renders one render product and denoises it.
//
// 1. It reads the pass state's AOV bindings (HdRenderPassAovBinding): the
//    buffers of the product's vars come first, in its order, then those of
//    the denoise's inputs it has no var of. Each binding whose render var a
//    device renders becomes a film var; each of the product's vars, a var
//    the display shows; the denoise's inputs and outputs are found by
//    their bindings' aovName.
// 2. It makes the frame parameters of the product, with the frame's
//    shutter, the film's layout, a pass counter of the product's samples
//    per pixel, the counter every device takes its passes from, and one
//    host film per device, which the device hands its film to.
// 3. If a display is given, the devices copy their films into the host
//    films after every batch, and a host thread of the display's own
//    merges them into the render buffers every 250 ms and shows the whole
//    window.
// 4. Every device renders on its own host thread until the counter is
//    exhausted, or stopped: with a run control, a host thread of its own
//    polls it every few tens of milliseconds and stops the counter once the
//    run is asked to stop. The pass waits for all of them, each marking its
//    watch done as its render returns, so that a checkpoint stops waiting
//    for its copy. A counter left with passes never taken, unless stopped,
//    means no device could render, which fails the pass. With a progress,
//    the product is told rendering before the devices start, with the
//    devices' films, a copy request every device reads between batches, and
//    their watches; and told ended once merged, with the passes the merge
//    took in, or as holding none when it failed.
//    Each device's thread reads the clock before and after the device's
//    render, and the device records each batch it renders into a log of
//    its own, sized before the render starts and allocated by the device
//    in its own memory, when the batches are traced.
//    Its phase ends there, and the merge, a phase with no line, merges the
//    host films into the render buffers, in the devices' order, and shows
//    them once more. Each phase keeps its time, as its ProgressPhase
//    measured it, in the product's statistics, once the devices have
//    returned; so does each device's passes and time, which a debug line
//    gives with its share of the product's passes, and each batch, which a
//    trace line gives, all written after the render, never from it.
// 5. If the product has a denoised var, and its counter was not stopped,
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
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "denoiser.h"
#include "device_lines.h"
#include "frame_progress.h"
#include "render_vars.h"
#include "umbra/core/error.h"
#include "umbra/core/floating_point.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/frame_statistics.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/delegate/session.h"
#include "umbra/device/device.h"
#include "umbra/device/device_threads.h"
#include "umbra/device/film.h"
#include "umbra/device/image.h"
#include "umbra/device/worker_figures.h"

namespace umbra::delegate::internal {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The frame parameters of `product`, with the shutter of `frame`, rendering
// `vars` and handing their films to the host as `mirroring` says: the
// frame's are per settings, and the product's own camera, image, motion
// blur, depth of field and samples replace them.
device::FrameParameters FrameOf(const RenderProduct& product,
                                const device::FrameParameters& frame,
                                std::span<const device::FilmVar> vars,
                                device::FilmMirroring mirroring) {
  return {
      .shutter = frame.shutter,
      .camera = product.camera,
      .image = ImageOf(product),
      .motion_blur = product.motion_blur,
      .depth_of_field = product.depth_of_field,
      .samples_per_pixel = product.samples_per_pixel,
      .vars = vars,
      .mirroring = mirroring,
  };
}

// How often the watch of a run control looks whether the run is asked to
// stop: often enough that a signal stops the devices within a batch or so,
// rarely enough to cost nothing.
constexpr std::chrono::milliseconds kStopPoll{20};

// How often a display's thread merges the devices' films and shows the
// whole window: often enough to watch the noise clear, rarely enough that
// merging every pixel of every film costs little beside the render.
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
  // The devices' films, which they copy after every batch for the display.
  FilmMerge merge;
};

// Shows `feed`'s product on `display` while the devices render, until `stop`
// is requested: every kDisplayInterval it merges the devices' films into
// the render buffers and shows the whole window, once any pass is
// rendered. The render pass merges and shows the last films, and ends the
// display.
void Feed(const std::stop_token& stop, Display& display,
          const DisplayFeed& feed) {
  // Every host thread of the render computes with the same floating point
  // modes (see include/umbra/core/floating_point.h).
  core::ConfigureThreadFloatingPoint();
  display.Begin(*feed.product, feed.vars);
  const FilmMerge& merge = feed.merge;
  // An interruptible sleep: it wakes when the interval passes, or at once
  // when the devices are done.
  std::mutex mutex;
  std::condition_variable_any wake;
  std::unique_lock lock(mutex);
  while (!stop.stop_requested()) {
    if (device::MergeFilms(merge.films, *merge.layout, merge.vars) > 0) {
      display.Update(feed.product->window);
    }
    wake.wait_for(lock, stop, kDisplayInterval, [] { return false; });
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

// The position of `device` among `devices`.
std::size_t IndexOf(std::span<device::Device* const> devices,
                    const device::Device& device) {
  return static_cast<std::size_t>(std::ranges::distance(
      devices.begin(), std::ranges::find(devices, &device)));
}

// The element of `items` at `index`, which is within it.
template <typename T>
T& At(std::span<T> items, std::size_t index) {
  return items.subspan(index, 1).front();
}

// What one device's thread keeps of its render, besides its film: written
// by that thread only, and read once every device has returned.
struct DeviceRun {
  // The batches the device rendered, when they are traced.
  device::BatchLog batches;
  // Its time rendering, between two reads of the clock on its thread.
  std::chrono::steady_clock::duration time{};
};

// A product's render on its devices: what each device's host thread reads.
struct DeviceRender {
  // The devices, each rendering on a host thread of its own.
  std::span<device::Device* const> devices;
  // The product's frame parameters.
  const device::FrameParameters* frame;
  // The counter the devices take the product's passes from.
  device::PassCounter* passes;
  // One host film per device, in their order, which it hands its film to.
  std::span<device::HostFilm> films;
  // One run per device, in their order.
  std::span<DeviceRun> runs;
  // One watch per device, in their order, which a checkpoint reads.
  std::span<DeviceWatch> watches;
  // What asks the run to stop; null when nothing does.
  const RunControl* UMBRA_NULLABLE control;
  // The passes the film of a resumed product's checkpoint holds, which no
  // device renders; 0 for a product rendered from nothing.
  std::uint64_t held = 0;
};

// Stops `passes` once `control` asks the run to stop, polling it every
// kStopPoll until `stop` is requested.
void WatchStop(const std::stop_token& stop, const RunControl& control,
               device::PassCounter& passes) {
  std::mutex mutex;
  std::condition_variable_any wake;
  std::unique_lock lock(mutex);
  while (!stop.stop_requested()) {
    if (control.requested() != RunStop::kNone) {
      passes.Stop();
      return;
    }
    wake.wait_for(lock, stop, kStopPoll, [] { return false; });
  }
}

// Renders `render`'s product on every device at once, each on a host
// thread of its own, while `feed`'s display, if any, shows it from a thread
// of its own, until every device is done. Fails as OnEachDevice does, or
// with kUnavailable when no device took the product's passes.
std::expected<void, Error> RenderOnDevices(const DeviceRender& render,
                                           const DisplayFeed& feed) {
  // Shows the product until the devices are done, then ends.
  std::optional<std::jthread> shown;
  if (feed.display != nullptr) {
    shown.emplace(Feed, std::ref(*feed.display), std::cref(feed));
  }
  // Stops the counter once the run is asked to stop, until the devices are
  // done.
  std::optional<std::jthread> watched;
  if (render.control != nullptr) {
    watched.emplace(WatchStop, std::cref(*render.control),
                    std::ref(*render.passes));
  }
  auto rendered =
      device::OnEachDevice(render.devices, [&render](device::Device& device) {
        const std::size_t index = IndexOf(render.devices, device);
        DeviceRun& run = At(render.runs, index);
        const auto start = std::chrono::steady_clock::now();
        auto result = device.Render(*render.frame, *render.passes,
                                    At(render.films, index), run.batches);
        run.time = std::chrono::steady_clock::now() - start;
        At(render.watches, index).done.store(true, std::memory_order_release);
        return result;
      });
  watched.reset();
  shown.reset();
  if (!rendered.has_value()) {
    return rendered;
  }
  // Every device returned without error, yet passes were left, and the
  // counter was not stopped: none of them takes passes of this product.
  if (!render.passes->IsStopped() &&
      render.passes->taken() < render.passes->count()) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("no device rendered '{}': {} {} no passes",
                          feed.product->file, Names(render.devices),
                          render.devices.size() == 1 ? "takes" : "take")));
  }
  return {};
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

// Each counted device's part of `render`'s product (see
// device::Device::IsCounted), from its film and its run, in the devices'
// order; logs each at debug, with its share of the product's passes, then
// each batch it recorded at trace.
std::vector<DeviceRenderStatistics> DevicesOf(const DeviceRender& render,
                                              const RenderProduct& product) {
  std::vector<DeviceRenderStatistics> devices;
  devices.reserve(render.devices.size());
  std::vector<std::uint64_t> passes;
  passes.reserve(render.devices.size());
  std::vector<std::size_t> indices;
  indices.reserve(render.devices.size());
  for (std::size_t index = 0; index < render.devices.size(); ++index) {
    if (!At(render.devices, index)->IsCounted()) {
      continue;
    }
    indices.push_back(index);
    devices.push_back({
        .name = std::string(At(render.devices, index)->name()),
        .passes = PassesOf(At(render.films, index)),
        .time = At(render.runs, index).time,
    });
    passes.push_back(devices.back().passes);
  }
  const std::vector<std::uint64_t> shares =
      PercentagesOf(passes, render.passes->count());
  for (std::size_t index = 0; index < devices.size(); ++index) {
    const DeviceRenderStatistics& device = At(std::span(devices), index);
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
  return devices;
}

// The remote workers' parts of `render`'s product, in the devices' order;
// logs each at debug.
std::vector<device::WorkerFigures> WorkersOf(const DeviceRender& render,
                                             const RenderProduct& product) {
  std::vector<device::WorkerFigures> workers;
  for (const device::Device* const device : render.devices) {
    std::ranges::move(device->last_render_workers(),
                      std::back_inserter(workers));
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
                MergeStatistics& statistics) {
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
MergeStatistics Merge(const DisplayFeed& feed, device::PassRanges& ranges) {
  const FilmMerge& merge = feed.merge;
  core::ProgressPhase phase(std::format("Merging {}", feed.product->file),
                            "films", merge.films.size(),
                            core::ProgressRate::kHidden,
                            core::ProgressLine::kNone);
  device::MergeFilms(merge.films, *merge.layout, merge.vars, &ranges);
  if (feed.display != nullptr) {
    feed.display->Update(feed.product->window);
  }
  MergeStatistics statistics{.time = phase.Finish(), .films = 0, .bytes = 0};
  // Counted after the phase, so that its time is the merge's alone.
  CountFilms(merge.films, statistics);
  UMBRA_LOG_DEBUG(kDevice, "merge {}: {} {}, {}, {}", feed.product->file,
                  statistics.films, statistics.films == 1 ? "film" : "films",
                  core::FormatBytes(statistics.bytes),
                  core::FormatDuration(statistics.time));
  return statistics;
}

// Sets each of `watches` to whether a checkpoint waits for the copy of the
// device of `devices` in its place.
void WatchDevices(std::span<device::Device* const> devices,
                  std::span<DeviceWatch> watches) {
  for (const auto& [watch, device] : std::views::zip(watches, devices)) {
    watch.wait =
        device->IsCounted() ? DeviceWait::kAwaited : DeviceWait::kSkipped;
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

// Renders `render`'s product as RenderOnDevices does, in `phase`, which it
// ends, then merges its films; keeps both phases' figures in `statistics`,
// and gives the passes merged.
std::expected<device::PassRanges, Error> RenderAndMerge(
    const DeviceRender& render, const DisplayFeed& feed,
    core::ProgressPhase& phase, ProductStatistics& statistics) {
  if (auto rendered = RenderOnDevices(render, feed); !rendered.has_value()) {
    return std::unexpected(std::move(rendered.error()));
  }
  const std::uint64_t pixels = PixelsOf(*feed.product);
  std::vector<DeviceRenderStatistics> devices =
      DevicesOf(render, *feed.product);
  // A product the run stopped ends at the passes its devices rendered, not
  // at its samples per pixel.
  if (render.passes->IsStopped()) {
    std::uint64_t rendered = render.held;
    for (const DeviceRenderStatistics& device : devices) {
      rendered += device.passes;
    }
    phase.SetTotal(rendered);
  }
  statistics.render = {
      .time = phase.Finish({{.value = pixels, .noun = "pixels"}}),
      .samples_per_pixel = render.passes->count(),
      .pixels = pixels,
      .devices = std::move(devices),
      .workers = WorkersOf(render, *feed.product),
  };
  device::PassRanges ranges;
  statistics.merge = Merge(feed, ranges);
  return ranges;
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
  for (const RenderVarTraits& var : kRenderVars) {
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
    names.reserve(kRenderVars.size());
    for (const RenderVarTraits& var : kRenderVars) {
      names.emplace_back(std::string(var.name));
    }
    return names;
  }();
  return kNames.at(static_cast<std::size_t>(source));
}

RenderPass::RenderPass(pxr::HdRenderIndex* index,
                       const pxr::HdRprimCollection& collection,
                       std::span<device::Device* const> devices)
    : pxr::HdRenderPass(index, collection), devices_(devices) {}

void RenderPass::SetProduct(const RenderProduct& product,
                            const device::FrameParameters& frame,
                            ProductStatistics& statistics,
                            Denoiser* UMBRA_NULLABLE denoiser,
                            Display* UMBRA_NULLABLE display) {
  product_ = &product;
  frame_ = &frame;
  statistics_ = &statistics;
  denoiser_ = denoiser;
  display_ = display;
}

void RenderPass::SetTracking(ProductTracking tracking) { tracking_ = tracking; }

std::expected<void, Error> RenderPass::TakeResult() {
  return std::exchange(result_, std::nullopt)
      .value_or(std::unexpected(
          Error(ErrorCode::kInternal, "the render pass did not run")));
}

void RenderPass::_Execute(const pxr::HdRenderPassStateSharedPtr& state,
                          const pxr::TfTokenVector& /*render_tags*/) {
  if (product_ == nullptr) {
    result_ = std::unexpected(
        Error(ErrorCode::kInternal, "the render pass has no product"));
    return;
  }
  const pxr::HdRenderPassAovBindingVector& bindings = state->GetAovBindings();
  const BoundVars bound = BoundVarsOf(*product_, bindings);
  const DenoiseBuffers denoise = DenoiseBuffersOf(bindings);
  end_ = ProductEnd::kWhole;
  // A product whose counter was stopped holds fewer passes than it asks
  // for, and is not written: denoising it would be wasted.
  result_ = Render(bound.rendered, bound.shown).and_then([&] {
    return end_ == ProductEnd::kStopped ? std::expected<void, Error>()
                                        : Denoise(denoise);
  });
  if (display_ != nullptr) {
    if (result_->has_value() && !denoise.outputs.empty()) {
      display_->Update(product_->window);
    }
    display_->End();
  }
}

std::expected<void, Error> RenderPass::Render(
    std::span<const device::FilmVar> vars, std::span<const RenderedVar> shown) {
  if (product_ == nullptr || frame_ == nullptr || statistics_ == nullptr) {
    return std::unexpected(
        Error(ErrorCode::kInternal, "the render pass has no product"));
  }
  const RenderProduct& product = *product_;
  // What a checkpoint asks the devices for copies of their films with.
  device::CopyRequest copies;
  // With a display, the devices copy their films after every batch for it.
  device::FrameParameters frame =
      FrameOf(product, *frame_, vars,
              display_ != nullptr ? device::FilmMirroring::kEveryBatch
                                  : device::FilmMirroring::kAtTheEnd);
  if (tracking_.progress != nullptr) {
    frame.copies = &copies;
  }
  // The devices plan the same layout; without one, for too many vars, they
  // all fail, and nothing is merged.
  const device::FilmLayout layout =
      device::PlanFilm(frame).value_or(device::FilmLayout());
  return RenderOnce(frame, layout, copies, vars, shown);
}

namespace {

// The pass counter of a product of `frame`, counting into `phase`, whose
// total it sets: of every pass, or of those `resumed`'s checkpoint, if any,
// does not hold.
device::PassCounter PassesOf(const device::FrameParameters& frame,
                             const CheckpointProduct* UMBRA_NULLABLE resumed,
                             core::ProgressPhase& phase) {
  phase.SetTotal(frame.samples_per_pixel);
  return resumed == nullptr
             ? device::PassCounter(frame.samples_per_pixel, &phase)
             : device::PassCounter(frame.samples_per_pixel, resumed->ranges,
                                   &phase);
}

// How many films a product of `devices` devices merges: one per device,
// then a resumed product's checkpoint's, if `resumed`, which a merge and a
// checkpoint read as one more device's that is done.
std::size_t FilmCount(std::size_t devices,
                      const CheckpointProduct* UMBRA_NULLABLE resumed) {
  return devices + (resumed != nullptr ? 1 : 0);
}

}  // namespace

std::expected<void, Error> RenderPass::RenderOnce(
    const device::FrameParameters& frame, const device::FilmLayout& layout,
    device::CopyRequest& copies, std::span<const device::FilmVar> vars,
    std::span<const RenderedVar> shown) {
  const CheckpointProduct* UMBRA_NULLABLE const resumed = tracking_.resumed;
  // The phase ends, failed, before the error is reported.
  core::ProgressPhase phase(std::format("Rendering {}", product_->file), "spp",
                            core::ProgressRate::kShown);
  device::PassCounter passes = PassesOf(frame, resumed, phase);
  std::vector<device::HostFilm> films(FilmCount(devices_.size(), resumed));
  std::vector<DeviceWatch> watches(films.size());
  if (auto started = StartFilms(frame, layout, films, watches);
      !started.has_value()) {
    return started;
  }
  std::vector<DeviceRun> runs = RunsOf(devices_.size(), passes.count());
  const DeviceRender render{
      .devices = devices_,
      .frame = &frame,
      .passes = &passes,
      .films = std::span(films).first(devices_.size()),
      .runs = runs,
      .watches = std::span(watches).first(devices_.size()),
      .control = tracking_.control,
      .held = resumed != nullptr ? resumed->ranges.passes() : 0,
  };
  const DisplayFeed feed{
      .display = display_,
      .product = product_,
      .vars = shown,
      .merge = {.films = films, .layout = &layout, .vars = vars},
  };
  BeginTracking({
      .films = films,
      .layout = &layout,
      .copies = &copies,
      .devices = watches,
  });
  const auto merged = RenderAndMerge(render, feed, phase, *statistics_);
  end_ = passes.IsStopped() ? ProductEnd::kStopped : ProductEnd::kWhole;
  EndTracking(merged, vars);
  return merged.transform([](const device::PassRanges& /*ranges*/) {});
}

std::expected<void, Error> RenderPass::StartFilms(
    const device::FrameParameters& frame, const device::FilmLayout& layout,
    std::span<device::HostFilm> films, std::span<DeviceWatch> watches) const {
  WatchDevices(devices_, watches);
  if (tracking_.resumed == nullptr || films.empty() || watches.empty()) {
    return {};
  }
  // No device renders into it: a checkpoint takes it as it is.
  watches.back().done.store(true, std::memory_order_release);
  return WriteResumed(*tracking_.resumed, *product_, frame, layout,
                      films.back());
}

void RenderPass::BeginTracking(const RenderingProduct& rendering) const {
  if (tracking_.progress != nullptr) {
    tracking_.progress->BeginProduct(tracking_.index, rendering);
  }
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
