// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a frame is denoised and written: see frame_write.h.
//
// 1. A product frame's render buffers are views: those a device renders,
//    the planes of its folded film, with no copy, but for a plane of light,
//    whose ACEScg is made in a buffer of its own
//    (include/umbra/render/film_color.h), since the film must stay XYZ for a
//    checkpoint when the write fails; those denoised, buffers of their own, the
//    first written by the denoise and copied into the others, since every
//    denoised var holds the same image.
// 2. The denoiser is created the first time a product needs it, on the
//    host's CPU, and kept for the run; the write's thread is its only user.
// 3. Each product is denoised, as a phase of its own, then written, with
//    its time and IO measured over its write; its films are then freed, so
//    that the next frame's films of the product start.

#include "frame_write.h"

#include <algorithm>
#include <atomic>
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

#include "product_frame_state.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/coordinator/frame_report.h"
#include "umbra/core/error.h"
#include "umbra/core/io_wait.h"
#include "umbra/core/log.h"
#include "umbra/core/progress.h"
#include "umbra/core/thread_setup.h"
#include "umbra/device/film_layout.h"
#include "umbra/ext/oiio/oiio.h"
#include "umbra/render/buffer_layout.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/denoiser.h"
#include "umbra/render/film_color.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/product_file.h"
#include "umbra/render/render_product.h"
#include "umbra/render/render_vars.h"

namespace umbra::coordinator {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// Whether `film`'s product has a denoised var.
bool HasDenoisedVar(const ProductFrameState& film) {
  return std::ranges::any_of(film.slots, [](const render::BufferSlot& slot) {
    return slot.source == render::RenderVarSource::kDenoisedColor;
  });
}

// The pixels of each of a product frame's render buffers, for its denoise
// and its file: the planes of the slots a device renders, viewed in its
// folded film or converted, and the denoised slots' own buffers.
struct FrameBuffers {
  // One per slot, in order.
  std::vector<std::span<const float>> pixels;
  // The denoised slots' storage, in order: the first holds the denoise's
  // output, which the others copy.
  std::vector<std::vector<float>> denoised;
  // The storage of the slots whose film holds light: its ACEScg.
  std::vector<std::vector<float>> converted;
};

// The buffers of `film`, folded whole, over `planes`, its folded film.
FrameBuffers BuffersOf(const ProductFrameState& film,
                       std::span<const float> planes) {
  const auto pixels = static_cast<std::size_t>(film.product.window.width()) *
                      static_cast<std::size_t>(film.product.window.height());
  FrameBuffers buffers;
  buffers.denoised.reserve(film.slots.size());
  buffers.converted.reserve(film.slots.size());
  std::size_t plane = 0;
  for (const render::BufferSlot& slot : film.slots) {
    const std::size_t floats = pixels * slot.channels;
    const render::RenderVarTraits& var = render::RenderVarOf(slot.source);
    if (!var.rendered.has_value()) {
      buffers.pixels.emplace_back(buffers.denoised.emplace_back(floats, 0.0F));
      continue;
    }
    const device::FilmPlane& placed = film.layout.storage.at(plane);
    ++plane;
    std::span<const float> shown =
        planes.subspan(static_cast<std::size_t>(placed.offset), floats);
    if (var.film != render::FilmValue::kAsShown) {
      std::vector<float>& converted = buffers.converted.emplace_back(floats);
      render::ShowPlane(var.film, shown, converted);
      shown = converted;
    }
    buffers.pixels.push_back(shown);
  }
  return buffers;
}

// The first of `film`'s buffers in `buffers` of `source`; empty when it has
// none.
std::span<const float> BufferOf(const ProductFrameState& film,
                                const FrameBuffers& buffers,
                                render::RenderVarSource source) {
  for (std::size_t index = 0; index < film.slots.size(); ++index) {
    if (film.slots.at(index).source == source) {
      return buffers.pixels.at(index);
    }
  }
  return {};
}

// Copies the first of `buffers`' denoised buffers, the denoise's output,
// into the others.
void CopyDenoised(FrameBuffers& buffers) {
  const std::span<const float> output = buffers.denoised.front();
  for (std::vector<float>& other : std::span(buffers.denoised).subspan(1)) {
    std::ranges::copy(output, other.begin());
  }
}

// Denoises `film`'s color into its denoised buffers, which it has, with
// `denoiser`, as a phase of its own, "Denoising <file>", one image,
// denoised once, in every denoised var; gives its figures.
std::expected<render::DenoiseStatistics, Error> DenoiseFilm(
    const ProductFrameState& film, FrameBuffers& buffers,
    render::Denoiser& denoiser) {
  using enum render::RenderVarSource;
  const std::span<const float> color = BufferOf(film, buffers, kColor);
  const std::span<const float> albedo = BufferOf(film, buffers, kAlbedo);
  const std::span<const float> normal = BufferOf(film, buffers, kNormal);
  if (color.empty() || albedo.empty() || normal.empty() ||
      buffers.denoised.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInternal,
              std::format("{}: no buffer to denoise", film.product.file)));
  }
  const std::span<float> output = buffers.denoised.front();
  const render::RenderProduct& product = film.product;
  const std::uint64_t pixels =
      static_cast<std::uint64_t>(product.window.width()) *
      static_cast<std::uint64_t>(product.window.height());
  core::ProgressPhase phase(std::format("Denoising {}", product.file), "pixels",
                            pixels);
  if (auto denoised = denoiser.Denoise(
          {
              .width = product.window.width(),
              .height = product.window.height(),
              .color = color,
              .albedo = albedo,
              .normal = normal,
              .output = output,
          },
          phase);
      !denoised.has_value()) {
    return std::unexpected(
        Error(denoised.error().code(),
              std::format("{}: {}", product.file, denoised.error().message())));
  }
  CopyDenoised(buffers);
  return render::DenoiseStatistics{
      .time = phase.Finish(),
      .pixels = pixels,
      .device = "cpu",
  };
}

// Writes `film`'s product, of the frame at `time_code`, from `buffers`, whose
// stage counts `time_codes_per_second`; gives the write's figures, its time and
// IO measured over it.
std::expected<render::WriteStatistics, Error> Write(
    const ProductFrameState& film, const FrameBuffers& buffers,
    std::optional<double> time_code, double time_codes_per_second) {
  const core::IoMeter meter;
  const auto start = std::chrono::steady_clock::now();
  render::RenderedProduct rendered{.product = &film.product, .vars = {}};
  for (std::size_t index = 0; index < film.product.vars.size(); ++index) {
    rendered.vars.push_back({
        .var = &film.product.vars.at(index),
        .pixels = buffers.pixels.at(index),
    });
  }
  const auto written =
      render::WriteProduct(rendered, time_code, time_codes_per_second);
  if (!written.has_value()) {
    return std::unexpected(written.error());
  }
  render::WriteStatistics statistics{
      .time = std::chrono::steady_clock::now() - start,
      .files = 1,
      .bytes = written->bytes,
      .vars = film.product.vars.size(),
      .channels = written->channels,
      .compression = std::string(ext::oiio::kExrCompression),
      .io = meter.Read(),
  };
  UMBRA_LOG_INFO(kCluster, "Wrote {}", film.product.file);
  return statistics;
}

// Denoises `film`, folded whole, if it asks for it, with `denoiser`, and
// writes it, a product of the frame at `time_code` of a stage that counts
// `time_codes_per_second`; gives its report.
std::expected<ProductReport, Error> Finish(ProductFrameState& film,
                                           std::optional<double> time_code,
                                           double time_codes_per_second,
                                           RunDenoiser& denoiser) {
  FrameBuffers buffers = BuffersOf(film, film.fold->film());
  ProductReport report{
      .file = film.product.file,
      .pixels = static_cast<std::uint64_t>(film.product.window.width()) *
                static_cast<std::uint64_t>(film.product.window.height()),
      .samples_per_pixel = film.product.samples_per_pixel,
      .films = film.fold->films(),
      .denoise = std::nullopt,
      .write = {},
  };
  if (HasDenoisedVar(film)) {
    const auto made = denoiser.Get();
    if (!made.has_value()) {
      return std::unexpected(made.error());
    }
    auto denoised = DenoiseFilm(film, buffers, **made);
    if (!denoised.has_value()) {
      return std::unexpected(denoised.error());
    }
    report.denoise = *std::move(denoised);
  }
  film.figures.folded = film.fold->folded();
  film.figures.passes_folded = film.fold->folded().passes();
  film.figures.films = film.fold->films();
  auto written = Write(film, buffers, time_code, time_codes_per_second);
  if (!written.has_value()) {
    return std::unexpected(written.error());
  }
  report.write = *std::move(written);
  return report;
}

}  // namespace

FrameWrite::FrameWrite(const WrittenFrame& frame,
                       std::vector<std::unique_ptr<ProductFrameState>> films,
                       RunDenoiser& denoiser, const FrameWriting& writing)
    : films_(std::move(films)), release_(films_.size()) {
  thread_ = std::jthread([this, frame, &denoiser, writing] {
    core::ConfigureThread("write");
    if (writing) {
      writing(frame.frame);
    }
    WriteAll(frame, denoiser);
    ended_ = std::chrono::steady_clock::now();
    done_.store(true, std::memory_order_release);
  });
}

render::CheckpointFrame FrameWrite::CheckpointOfFailed(
    std::optional<double> time_code) {
  for (std::size_t index = 0; index < reports_.size(); ++index) {
    films_.at(index)->fold = nullptr;
    films_.at(index)->resumed = nullptr;
  }
  return CheckpointOf(time_code, films_);
}

std::expected<std::vector<ProductFrameFigures>, Error> FrameWrite::Join() {
  if (thread_.joinable()) {
    thread_.join();
  }
  if (!result_.has_value()) {
    return std::unexpected(result_.error());
  }
  return figures_;
}

void FrameWrite::WriteAll(const WrittenFrame& frame, RunDenoiser& denoiser) {
  for (std::size_t index = 0; index < films_.size(); ++index) {
    ProductFrameState& film = *films_.at(index);
    auto finished =
        Finish(film, frame.time_code, frame.time_codes_per_second, denoiser);
    if (!finished.has_value()) {
      result_ = std::unexpected(finished.error());
      return;
    }
    reports_.push_back(*std::move(finished));
    figures_.push_back(film.figures);
    release_.Free(index);
  }
}

}  // namespace umbra::coordinator
