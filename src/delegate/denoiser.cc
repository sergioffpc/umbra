// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a Denoiser runs Open Image Denoise's three RT filters over a render
// product's color, albedo and normal. Why they are three, and what each
// does, is in src/delegate/denoiser.h.
//
// 1. Create makes the OIDN device (CUDA on the chosen GPU, else the CPU)
//    and three RT filters: one for the albedo, one for the normal, and the
//    color's, set to HDR input, clean auxiliary images and high quality,
//    each with a progress monitor.
// 2. Denoise checks that the images hold width × height pixels, then sizes
//    the four device buffers (color and output RGBA, albedo and normal RGB)
//    only when the size changed, binding them to the filters and committing
//    them once per size: OIDN prepares a filter for its images when the
//    filter is committed.
// 3. It copies the color, albedo and normal into the device buffers.
// 4. It runs the albedo prefilter and the normal prefilter in place, each
//    writing its denoised image over its input, then the color filter,
//    which reads the cleaned albedo and normal and writes the output.
// 5. It copies the output back, and copies the color's alpha into it, as
//    the filters read and write only the RGB of an RGBA pixel, through a
//    pixel stride of four floats.
//
// The progress phase counts the image's pixels once: a third for each
// filter, added as OIDN's monitor reports the fraction of a filter done,
// and completed when the filter returns.

#include "denoiser.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/session.h"
#include "umbra/ext/oidn/owners.h"

namespace umbra::delegate::internal {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;
using ::umbra::ext::oidn::Buffer;
using ::umbra::ext::oidn::Filter;
using ::umbra::ext::oidn::Image;

// The bytes of an RGBA pixel of float32, as the color and the output hold
// it: also the pixel stride the color filter reads its RGB through.
constexpr std::size_t kRgbaBytes = 4 * sizeof(float);
// The bytes of an RGB pixel of float32, as the albedo and the normal hold
// it, tightly packed.
constexpr std::size_t kRgbBytes = 3 * sizeof(float);

// The progress of one filter: the share of the phase's pixels it counts,
// added as OIDN reports the fraction of its work done.
class FilterProgress {
 public:
  // Starts counting `share` pixels into `phase`.
  void Begin(core::ProgressPhase& phase, std::uint64_t share) {
    phase_ = &phase;
    share_ = share;
    counted_.store(0, std::memory_order_relaxed);
  }

  // Counts what the filter has not counted yet, once it is done.
  void Complete() {
    const std::uint64_t counted =
        counted_.exchange(share_, std::memory_order_relaxed);
    if (phase_ != nullptr && counted < share_) {
      phase_->Add(share_ - counted);
    }
  }

  // The filter's progress monitor, on OIDN's threads: adds the growth of
  // `fraction`, from 0 to 1, times the share of the FilterProgress `user`,
  // then tells OIDN to continue, always. It neither allocates nor locks.
  static bool ShouldContinue(void* UMBRA_NULLABLE user, double fraction)
      [[clang::nonblocking]] {
    auto* const progress = static_cast<FilterProgress*>(user);
    if (progress != nullptr) {
      progress->Advance(fraction);
    }
    return true;
  }

 private:
  // Adds the growth of `fraction` times the share.
  void Advance(double fraction) [[clang::nonblocking]] {
    if (phase_ == nullptr) {
      return;
    }
    const auto target = static_cast<std::uint64_t>(
        std::clamp(fraction, 0.0, 1.0) * static_cast<double>(share_));
    // Raise counted_ to target and add the difference, unless another
    // thread has already raised it as far: the thread whose exchange wins
    // adds exactly the pixels it raised it by.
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
  core::ProgressPhase* phase_ = nullptr;
  // The pixels the filter counts in all, once it completes.
  std::uint64_t share_ = 0;
  // The pixels counted so far, at most share_: atomic, as the monitor runs
  // on OIDN's threads, and only ever raised, so that a fraction reported
  // late never counts a pixel twice.
  std::atomic<std::uint64_t> counted_{0};
};

// The OIDN device on `device`, committed: OIDN's CUDA device on the GPU of
// its CUDA ordinal, else its CPU device. Fails with OIDN's cause.
std::expected<ext::oidn::Device, Error> NewDevice(const DenoiseDevice& device) {
  if (device.cuda_ordinal.has_value()) {
    return ext::oidn::Device::CreateCuda(*device.cuda_ordinal);
  }
  return ext::oidn::Device::CreateCpu();
}

// The pixels of `images`, width × height: 0 when either is not above 0 or
// when a span does not hold exactly that many pixels of its channels (4
// for the color and the output, 3 for the albedo and the normal).
std::size_t PixelsOf(const DenoiseImages& images) {
  if (images.width <= 0 || images.height <= 0) {
    return 0;
  }
  const std::size_t pixels = static_cast<std::size_t>(images.width) *
                             static_cast<std::size_t>(images.height);
  const bool fits =
      images.color.size() == pixels * 4 && images.albedo.size() == pixels * 3 &&
      images.normal.size() == pixels * 3 && images.output.size() == pixels * 4;
  return fits ? pixels : 0;
}

// Copies the alpha of the color of `images` into their output: the fourth
// float of every RGBA pixel, which no filter writes.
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

// The OIDN objects of a Denoiser, which outlive every denoise.
struct Denoiser::State {
  // Takes `created`, the committed device the filters will be created on,
  // which runs where `name` says.
  State(ext::oidn::Device created, std::string name)
      : device(std::move(created)), device_name(std::move(name)) {}

  // The OIDN device every filter and buffer belongs to.
  ext::oidn::Device device;
  // Where it runs, as Denoiser::device() gives it.
  std::string device_name;
  // The prefilter of the albedo, which denoises it in place.
  Filter albedo_filter;
  // The prefilter of the normal, which denoises it in place.
  Filter normal_filter;
  // The color's filter: HDR, clean auxiliary images, high quality.
  Filter color_filter;
  // The progress of each filter, which its monitor holds a pointer to: they
  // must not move while the filters live, which holds as the Denoiser keeps
  // its State behind a pointer.
  FilterProgress albedo_progress;
  FilterProgress normal_progress;
  FilterProgress color_progress;
  // The buffers, in the device's memory, for width × height pixels: the
  // color and the output RGBA, the albedo and the normal RGB. An empty
  // color buffer marks them unusable, after a failure, so that the next
  // denoise allocates them again.
  Buffer color;
  Buffer albedo;
  Buffer normal;
  Buffer output;
  // The size, in pixels, the buffers are allocated and the filters
  // committed for; 0 × 0 before the first denoise and after a failure.
  std::int32_t width = 0;
  std::int32_t height = 0;

  // Creates the filters, with their parameters and progress monitors.
  std::expected<void, Error> CreateFilters();
  // Sizes the buffers for `images`, if they are not, and binds them to the
  // filters: a frame of the same size reuses the buffers and the committed
  // filters as they are.
  std::expected<void, Error> Resize(const DenoiseImages& images);
  // Allocates the buffers for `pixels` pixels, freeing the old ones first so
  // that the device never holds both.
  std::expected<void, Error> Allocate(std::size_t pixels);
  // Binds the buffers to the filters, as images of `columns` × `rows`
  // pixels, and commits them.
  void BindImages(std::size_t columns, std::size_t rows);
  // Copies the color, the albedo and the normal of `images` to the device.
  std::expected<void, Error> Upload(const DenoiseImages& images);
  // Runs the three filters over `pixels` pixels, counting them into
  // `phase`: the prefilters first, as the color's filter reads their output.
  std::expected<void, Error> RunFilters(std::size_t pixels,
                                        core::ProgressPhase& phase);
  // Runs `filter`, counting `share` pixels into `phase` through `progress`.
  std::expected<void, Error> Run(Filter& filter, FilterProgress& progress,
                                 std::uint64_t share,
                                 core::ProgressPhase& phase) const;
  // Copies the denoised color from the device into the output of `images`.
  std::expected<void, Error> Download(const DenoiseImages& images) const;
};

std::expected<void, Error> Denoiser::State::CreateFilters() {
  // RT is OIDN's filter for ray traced images; given only an albedo or a
  // normal image, it denoises that image alone.
  albedo_filter = Filter::Create(device, "RT");
  normal_filter = Filter::Create(device, "RT");
  color_filter = Filter::Create(device, "RT");
  if (auto checked = device.Check("create its filters"); !checked.has_value()) {
    return checked;
  }
  // The color is radiance (the flux a ray carries per unit projected area and
  // solid angle, in W/(m²·sr); see src/delegate/light.h), unbounded above; its
  // albedo and normal will be the prefilters' output, so the filter may take
  // them as noise-free.
  color_filter.Enable("hdr");
  color_filter.Enable("cleanAux");
  color_filter.SetQuality(ext::oidn::Quality::kHigh);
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
  if (images.width == width && images.height == height && !color.IsEmpty()) {
    return {};
  }
  const auto columns = static_cast<std::size_t>(images.width);
  const auto rows = static_cast<std::size_t>(images.height);
  if (auto allocated = Allocate(columns * rows); !allocated.has_value()) {
    return allocated;
  }
  BindImages(columns, rows);
  if (auto checked = device.Check("set up its filters"); !checked.has_value()) {
    color = Buffer();
    return checked;
  }
  width = images.width;
  height = images.height;
  // Four buffers: two of RGBA pixels and two of RGB ones.
  UMBRA_LOG_DEBUG(
      kOidn, "buffers for {}x{} pixels, {}", width, height,
      core::FormatBytes(2 * columns * rows * (kRgbaBytes + kRgbBytes)));
  return {};
}

std::expected<void, Error> Denoiser::State::Allocate(std::size_t pixels) {
  color = Buffer();
  albedo = Buffer();
  normal = Buffer();
  output = Buffer();
  width = 0;
  height = 0;
  color = Buffer::Create(device, pixels * kRgbaBytes);
  albedo = Buffer::Create(device, pixels * kRgbBytes);
  normal = Buffer::Create(device, pixels * kRgbBytes);
  output = Buffer::Create(device, pixels * kRgbaBytes);
  if (auto checked = device.Check("allocate its buffers");
      !checked.has_value()) {
    color = Buffer();
    return checked;
  }
  return {};
}

void Denoiser::State::BindImages(std::size_t columns, std::size_t rows) {
  // The albedo, the normal and the color as RGB images: the color and the
  // output are RGBA, of which the filter reads and writes RGB.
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
        .pixel_stride = kRgbaBytes,
    };
  };
  // Each prefilter writes its output over its input, so that the color's
  // filter reads the cleaned images from the same buffers.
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
    std::size_t pixels, core::ProgressPhase& phase) {
  // The color's filter counts what the two thirds leave, so that the
  // three shares add up to exactly `pixels`.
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
    Filter& filter, FilterProgress& progress, std::uint64_t share,
    core::ProgressPhase& phase) const {
  progress.Begin(phase, share);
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

std::string_view Denoiser::device() const { return state_->device_name; }

std::expected<std::unique_ptr<Denoiser>, Error> Denoiser::Create(
    const DenoiseDevice& device) {
  auto created = NewDevice(device);
  if (!created.has_value()) {
    return std::unexpected(std::move(created.error()));
  }
  auto state = std::make_unique<State>(
      *std::move(created),
      device.cuda_ordinal.has_value() ? device.name : std::string("cpu"));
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

std::expected<void, Error> Denoiser::Denoise(const DenoiseImages& images,
                                             core::ProgressPhase& progress) {
  State& state = *state_;
  const std::size_t pixels = PixelsOf(images);
  if (pixels == 0) {
    return std::unexpected(Error(
        ErrorCode::kInternal,
        std::format("Open Image Denoise: images that are not {}x{} pixels",
                    images.width, images.height)));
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
  // The filter wrote RGB only: the alpha is the color's.
  CopyAlpha(images);
  return {};
}

}  // namespace umbra::delegate::internal
