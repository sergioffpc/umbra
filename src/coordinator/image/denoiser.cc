// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a Denoiser runs Open Image Denoise's three RT filters over a render
// product's color, albedo and normal. Why there are three, and what each
// does, is in include/umbra/coordinator/image/denoiser.h.
//
// 1. Create makes the OIDN device: CUDA on the chosen GPU, else the CPU. It
//    makes three RT filters: one for the albedo, one for the normal, and the
//    color filter. The color filter takes HDR input and clean auxiliary
//    images, at high quality. Each filter has a progress monitor.
// 2. Denoise checks that the images hold width × height pixels.
// 3. Denoise sizes the four device buffers only when the size changed. The
//    color and the output are RGBA, the albedo and the normal RGB. It binds
//    the buffers to the filters and commits the filters, once per size. OIDN
//    prepares a filter for its images when the filter is committed.
// 4. Denoise copies the color, albedo and normal into the device buffers.
// 5. Denoise runs the albedo prefilter and the normal prefilter in place.
//    Each writes its denoised image over its input. Then the color filter
//    reads the cleaned albedo and normal, and writes the output.
// 6. Denoise copies the output back, then copies the color's alpha into it.
//    The filters read and write only the RGB of an RGBA pixel, through a
//    pixel stride of four floats.
//
// The progress phase counts the image's pixels once. Each filter counts a
// third. A filter adds its pixels as OIDN's monitor reports the fraction of
// the filter done, and completes its third when the filter returns.

#include "umbra/coordinator/image/denoiser.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <ranges>
#include <span>
#include <utility>

#include "umbra/base/bridge/oidn/owners.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.

namespace umbra::coordinator::image {
namespace {

using ::umbra::base::bridge::oidn::Buffer;
using ::umbra::base::bridge::oidn::Filter;
using ::umbra::base::bridge::oidn::Image;
using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The size of an RGBA pixel of float32, as the color and the output hold
// it. It is also the pixel stride through which the color filter reads RGB.
constexpr base::quantity::Bytes kRgbaPixel = base::quantity::BytesOf<float>(4);
// The size of an RGB pixel of float32, tightly packed, as the albedo and
// the normal hold it.
constexpr base::quantity::Bytes kRgbPixel = base::quantity::BytesOf<float>(3);

// The progress of one filter. The filter counts its part of the phase's
// pixels as OIDN reports the fraction of its work done.
class FilterProgress {
 public:
  // Starts counting `pixels` pixels into `phase`.
  void Begin(base::diagnostic::ProgressPhase& phase, std::uint64_t pixels) {
    phase_ = &phase;
    pixels_ = pixels;
    counted_.store(0, std::memory_order_relaxed);
  }

  // Counts the filter's pixels not counted yet, once the filter is done.
  void Complete() {
    const std::uint64_t counted =
        counted_.exchange(pixels_, std::memory_order_relaxed);
    if (phase_ != nullptr && counted < pixels_) {
      phase_->Add(pixels_ - counted);
    }
  }

  // The filter's progress monitor, which runs on OIDN's threads. Adds the
  // growth of `fraction`, from 0 to 1, times the pixels of the
  // FilterProgress `user`. Then tells OIDN to continue, always. It neither
  // allocates nor locks.
  static bool ShouldContinue(void* UMBRA_NULLABLE user, double fraction)
      [[clang::nonblocking]] {
    auto* const progress = static_cast<FilterProgress*>(user);
    if (progress != nullptr) {
      progress->Advance(base::quantity::ShareOf(fraction, 1.0));
    }
    return true;
  }

 private:
  // Adds the growth of `fraction` times the filter's pixels.
  void Advance(base::quantity::Fraction fraction) [[clang::nonblocking]] {
    if (phase_ == nullptr) {
      return;
    }
    const auto target = static_cast<std::uint64_t>(
        double{fraction.Value()} * static_cast<double>(pixels_));
    // Raise counted_ to target and add the difference, unless another
    // thread has raised counted_ as far already. The thread whose exchange
    // wins adds exactly the pixels by which it raised counted_.
    std::uint64_t counted = counted_.load(std::memory_order_relaxed);
    while (counted < target) {
      if (counted_.compare_exchange_weak(counted, target,
                                         std::memory_order_relaxed)) {
        phase_->Add(target - counted);
        return;
      }
    }
  }

  // The phase the filter counts into; null until Begin.
  base::diagnostic::ProgressPhase* phase_ = nullptr;
  // The pixels the filter counts in all, once it completes.
  std::uint64_t pixels_ = 0;
  // The pixels counted so far, at most pixels_. It is atomic, as the monitor
  // runs on OIDN's threads. It is only ever raised, so a fraction reported
  // late never counts a pixel twice.
  std::atomic<std::uint64_t> counted_{0};
};

// The committed OIDN device on `device`: OIDN's CUDA device on the GPU of
// that CUDA ordinal, else OIDN's CPU device. Fails with OIDN's cause.
std::expected<base::bridge::oidn::Device, Error> NewDevice(
    const DenoiseDevice& device) {
  if (device.cuda_ordinal.has_value()) {
    return base::bridge::oidn::Device::CreateCuda(*device.cuda_ordinal);
  }
  return base::bridge::oidn::Device::CreateCpu();
}

// The pixels of `images`, width × height. It is 0 when either is not above
// 0, or when a span does not hold exactly that many pixels of its channels.
// The color and the output have 4 channels, the albedo and the normal 3.
std::size_t PixelsOf(const DenoiseImages& images) {
  if (images.size.x() <= 0 || images.size.y() <= 0) {
    return 0;
  }
  const std::size_t pixels = static_cast<std::size_t>(images.size.x()) *
                             static_cast<std::size_t>(images.size.y());
  const bool fits =
      images.color.size() == pixels * 4 && images.albedo.size() == pixels * 3 &&
      images.normal.size() == pixels * 3 && images.output.size() == pixels * 4;
  return fits ? pixels : 0;
}

// Copies the alpha of the color of `images` into their output. The alpha is
// the fourth float of every RGBA pixel, which no filter writes.
void CopyAlpha(const DenoiseImages& images) {
  for (auto&& [denoised_alpha, noisy_alpha] : std::views::zip(
           images.output | std::views::drop(3) | std::views::stride(4),
           images.color | std::views::drop(3) | std::views::stride(4))) {
    denoised_alpha = noisy_alpha;
  }
}

}  // namespace

DenoiseDevice DenoiseDeviceOf(std::span<const Gpu> gpus) {
  DenoiseDevice denoise_device;
  for (const Gpu& gpu : gpus) {
    if (!denoise_device.cuda_ordinal.has_value() ||
        gpu.cuda_ordinal < *denoise_device.cuda_ordinal) {
      denoise_device = {.cuda_ordinal = gpu.cuda_ordinal, .name = gpu.name};
    }
  }
  return denoise_device;
}

// The OIDN objects of a Denoiser. They outlive every denoise.
struct Denoiser::State {
  // Takes `created`, the committed device on which the filters are created.
  explicit State(base::bridge::oidn::Device created)
      : device(std::move(created)) {}

  // The OIDN device every filter and buffer belongs to.
  base::bridge::oidn::Device device;
  // The prefilter of the albedo, which denoises it in place.
  Filter albedo_filter;
  // The prefilter of the normal, which denoises it in place.
  Filter normal_filter;
  // The color filter: HDR, clean auxiliary images, high quality.
  Filter color_filter;
  // The progress of each filter. Each monitor holds a pointer to its
  // progress, so the progress must not move while the filters live. That
  // holds, as the Denoiser keeps its State behind a pointer.
  FilterProgress albedo_progress;
  FilterProgress normal_progress;
  FilterProgress color_progress;
  // The buffers, in the device's memory, for width × height pixels. The
  // color and the output are RGBA, the albedo and the normal RGB. After a
  // failure, an empty color buffer marks the buffers unusable. The next
  // denoise then allocates them again.
  Buffer color;
  Buffer albedo;
  Buffer normal;
  Buffer output;
  // The size, in pixels, for which the buffers are allocated and the
  // filters committed. It is 0 × 0 before the first denoise and after a
  // failure.
  base::math::Vector2i<base::math::Raster> size;

  // Creates the filters, with their parameters and progress monitors.
  std::expected<void, Error> CreateFilters();
  // Sizes the buffers for `images`, unless they have that size already, and
  // binds them to the filters. A frame of the same size reuses the buffers
  // and the committed filters as they are.
  std::expected<void, Error> Resize(const DenoiseImages& images);
  // Allocates the buffers for `pixels` pixels. Frees the old buffers first,
  // so the device never holds both.
  std::expected<void, Error> Allocate(std::size_t pixels);
  // Binds the buffers to the filters, as images of `columns` × `rows`
  // pixels, and commits them.
  void BindImages(std::size_t columns, std::size_t rows);
  // Copies the color, the albedo and the normal of `images` to the device.
  std::expected<void, Error> Upload(const DenoiseImages& images);
  // Runs the three filters over `pixels` pixels, and counts the pixels into
  // `phase`. The prefilters run first, as the color filter reads their
  // output.
  std::expected<void, Error> RunFilters(std::size_t pixels,
                                        base::diagnostic::ProgressPhase& phase);
  // Runs `filter`, counting `pixels` pixels into `phase` through `progress`.
  std::expected<void, Error> Run(Filter& filter, FilterProgress& progress,
                                 std::uint64_t pixels,
                                 base::diagnostic::ProgressPhase& phase) const;
  // Copies the denoised color from the device into the output of `images`.
  std::expected<void, Error> Download(const DenoiseImages& images) const;
};

std::expected<void, Error> Denoiser::State::CreateFilters() {
  // RT is OIDN's filter for ray traced images. Given only an albedo or a
  // normal image, RT denoises that image alone.
  albedo_filter = Filter::Create(device, "RT");
  normal_filter = Filter::Create(device, "RT");
  color_filter = Filter::Create(device, "RT");
  if (auto checked = device.Check("create its filters"); !checked.has_value()) {
    return checked;
  }
  // The color is radiance, unbounded above (see
  // include/umbra/coordinator/image/denoiser.h). The color filter's albedo and
  // normal are the prefilters' output, so the filter may take them as
  // noise-free.
  color_filter.Enable("hdr");
  color_filter.Enable("cleanAux");
  color_filter.SetQuality(base::bridge::oidn::Quality::kHigh);
  albedo_filter.SetProgressMonitor(FilterProgress::ShouldContinue,
                                   &albedo_progress);
  normal_filter.SetProgressMonitor(FilterProgress::ShouldContinue,
                                   &normal_progress);
  color_filter.SetProgressMonitor(FilterProgress::ShouldContinue,
                                  &color_progress);
  return device.Check("set up its filters");
}

std::expected<void, Error> Denoiser::State::Resize(
    const DenoiseImages& images) {
  if (images.size == size && !color.IsEmpty()) {
    return {};
  }
  const auto columns = static_cast<std::size_t>(images.size.x());
  const auto rows = static_cast<std::size_t>(images.size.y());
  if (auto allocated = Allocate(columns * rows); !allocated.has_value()) {
    return allocated;
  }
  BindImages(columns, rows);
  if (auto checked = device.Check("set up its filters"); !checked.has_value()) {
    color = Buffer();
    return checked;
  }
  size = images.size;
  // Four buffers: two of RGBA pixels and two of RGB ones.
  UMBRA_LOG_DEBUG(kOidn, "buffers for {}x{} pixels, {}", size.x(), size.y(),
                  (kRgbaPixel + kRgbPixel) * std::uint64_t{2 * columns * rows});
  return {};
}

std::expected<void, Error> Denoiser::State::Allocate(std::size_t pixels) {
  color = Buffer();
  albedo = Buffer();
  normal = Buffer();
  output = Buffer();
  size = {};
  color = Buffer::Create(device, kRgbaPixel * std::uint64_t{pixels});
  albedo = Buffer::Create(device, kRgbPixel * std::uint64_t{pixels});
  normal = Buffer::Create(device, kRgbPixel * std::uint64_t{pixels});
  output = Buffer::Create(device, kRgbaPixel * std::uint64_t{pixels});
  if (auto checked = device.Check("allocate its buffers");
      !checked.has_value()) {
    color = Buffer();
    return checked;
  }
  return {};
}

void Denoiser::State::BindImages(std::size_t columns, std::size_t rows) {
  // The albedo, the normal and the color as RGB images. The color and the
  // output are RGBA, and the filter reads and writes their RGB.
  const auto rgb = [columns, rows](const Buffer& buffer) {
    return Image{
        .buffer = &buffer,
        .width = columns,
        .height = rows,
    };
  };
  const auto rgb_of_rgba = [columns, rows](const Buffer& buffer) {
    return Image{
        .buffer = &buffer,
        .width = columns,
        .height = rows,
        .pixel_stride = kRgbaPixel,
    };
  };
  // Each prefilter writes its output over its input. So the color filter
  // reads the cleaned images from the same buffers.
  albedo_filter.SetImage("albedo", rgb(albedo));
  albedo_filter.SetImage("output", rgb(albedo));
  normal_filter.SetImage("normal", rgb(normal));
  normal_filter.SetImage("output", rgb(normal));
  color_filter.SetImage("color", rgb_of_rgba(color));
  color_filter.SetImage("albedo", rgb(albedo));
  color_filter.SetImage("normal", rgb(normal));
  color_filter.SetImage("output", rgb_of_rgba(output));
  albedo_filter.Commit();
  normal_filter.Commit();
  color_filter.Commit();
}

std::expected<void, Error> Denoiser::State::Upload(
    const DenoiseImages& images) {
  color.Write(images.color);
  albedo.Write(images.albedo);
  normal.Write(images.normal);
  return device.Check("copy the images to its device");
}

std::expected<void, Error> Denoiser::State::RunFilters(
    std::size_t pixels, base::diagnostic::ProgressPhase& phase) {
  // The color filter counts what the two thirds leave. So the three parts
  // add up to exactly `pixels`.
  const std::uint64_t third = pixels / 3;
  if (auto run = Run(albedo_filter, albedo_progress, third, phase);
      !run.has_value()) {
    return run;
  }
  if (auto run = Run(normal_filter, normal_progress, third, phase);
      !run.has_value()) {
    return run;
  }
  return Run(color_filter, color_progress, pixels - (2 * third), phase);
}

std::expected<void, Error> Denoiser::State::Run(
    Filter& filter, FilterProgress& progress, std::uint64_t pixels,
    base::diagnostic::ProgressPhase& phase) const {
  progress.Begin(phase, pixels);
  filter.Execute();
  if (auto checked = device.Check("denoise"); !checked.has_value()) {
    return checked;
  }
  progress.Complete();
  return {};
}

std::expected<void, Error> Denoiser::State::Download(
    const DenoiseImages& images) const {
  output.Read(images.output);
  return device.Check("copy the denoised color from its device");
}

Denoiser::Denoiser(std::unique_ptr<State> state) : state_(std::move(state)) {}

Denoiser::~Denoiser() = default;

std::expected<std::unique_ptr<Denoiser>, Error> Denoiser::Create(
    const DenoiseDevice& device) {
  auto created = NewDevice(device);
  if (!created.has_value()) {
    return std::unexpected(std::move(created.error()));
  }
  auto state = std::make_unique<State>(*std::move(created));
  if (auto filters = state->CreateFilters(); !filters.has_value()) {
    return std::unexpected(std::move(filters.error()));
  }
  if (device.cuda_ordinal.has_value()) {
    UMBRA_LOG_DEBUG(kOidn, "denoising on {}, CUDA device {}", device.name,
                    *device.cuda_ordinal);
  } else {
    UMBRA_LOG_DEBUG(kOidn, "denoising on the CPU, {} threads",
                    state->device.threads());
  }
  return std::make_unique<Denoiser>(std::move(state));
}

std::expected<void, Error> Denoiser::Denoise(
    const DenoiseImages& images, base::diagnostic::ProgressPhase& progress) {
  State& state = *state_;
  const std::size_t pixels = PixelsOf(images);
  if (pixels == 0) {
    return std::unexpected(Error(
        ErrorCode::kInternal,
        std::format("Open Image Denoise: images that are not {}x{} pixels",
                    images.size.x(), images.size.y())));
  }
  if (auto resized = state.Resize(images); !resized.has_value()) {
    return resized;
  }
  if (auto uploaded = state.Upload(images); !uploaded.has_value()) {
    return uploaded;
  }
  if (auto run = state.RunFilters(pixels, progress); !run.has_value()) {
    return run;
  }
  if (auto downloaded = state.Download(images); !downloaded.has_value()) {
    return downloaded;
  }
  // The filter wrote RGB only. The alpha is the color's.
  CopyAlpha(images);
  return {};
}

}  // namespace umbra::coordinator::image
