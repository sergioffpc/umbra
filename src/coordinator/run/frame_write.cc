// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node denoises and writes the products of a frame. See
// src/coordinator/run/frame_write.h. A frame that is left unfinished is saved
// in its checkpoint first. Then, for each product:
//
// 1. Find the pixels of each render buffer of the product:
//    a. A buffer that a device rendered is a plane of the product film. It is
//       read where it lies.
//    b. A plane of light is converted from CIE XYZ to ACEScg, into memory of
//       its own (include/umbra/coordinator/image/film_color.h). The film itself
//       stays as it is, since a checkpoint needs it if the write fails.
//    c. A denoised buffer has memory of its own.
// 2. If the product has a denoised var, denoise the color, with the help of the
//    albedo and the normals. All denoised vars hold the same image, so it is
//    made once and copied to the others.
// 3. Count the pixels of the color that hold light, for the frame's report
//    (include/umbra/coordinator/image/lit_pixels.h).
// 4. Write the file, and measure its time and its IO.
// 5. Free the product film.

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

#include "checkpoints.h"
#include "product_frame_state.h"
#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/machine/io_wait.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/base/thread/thread_setup.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/metric/frame_counts.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/product/buffer_layout.h"
#include "umbra/contract/product/film_value.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/product/render_vars.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/image/denoiser.h"
#include "umbra/coordinator/image/film_color.h"
#include "umbra/coordinator/image/lit_pixels.h"
#include "umbra/coordinator/image/product_file.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// Whether `product_frame`'s product has a denoised var.
bool HasDenoisedVar(const ProductFrameState& product_frame) {
  return std::ranges::any_of(
      product_frame.slots, [](const contract::product::BufferSlot& slot) {
        return slot.source ==
               contract::product::RenderVarSource::kDenoisedColor;
      });
}

// The pixels of each render buffer of a product, for its denoise and its file.
struct FrameBuffers {
  // One per slot, in slot order.
  std::vector<std::span<const float>> pixels;
  // The memory of the denoised buffers, in the order of the slots. The denoiser
  // writes the first, and the others get a copy.
  std::vector<std::vector<float>> denoised;
  // The memory of the planes of light, in ACEScg.
  std::vector<std::vector<float>> converted;
};

// The buffers of `product_frame`, folded whole, over `planes`, its folded film.
FrameBuffers BuffersOf(const ProductFrameState& product_frame,
                       std::span<const float> planes) {
  const auto pixels =
      static_cast<std::size_t>(product_frame.product.window.width()) *
      static_cast<std::size_t>(product_frame.product.window.height());
  FrameBuffers buffers;
  buffers.denoised.reserve(product_frame.slots.size());
  buffers.converted.reserve(product_frame.slots.size());
  std::size_t plane = 0;
  for (const contract::product::BufferSlot& slot : product_frame.slots) {
    const std::size_t floats = pixels * slot.channels.Value();
    const contract::product::RenderVarTraits& var =
        contract::product::RenderVarOf(slot.source);
    if (!var.rendered.has_value()) {
      buffers.pixels.emplace_back(buffers.denoised.emplace_back(floats, 0.0F));
      continue;
    }
    const contract::film::FilmPlane& placed =
        product_frame.layout.storage.at(plane);
    ++plane;
    std::span<const float> shown =
        planes.subspan(placed.offset.Position(), floats);
    if (var.film != contract::product::FilmValue::kAsShown) {
      std::vector<float>& converted = buffers.converted.emplace_back(floats);
      image::ShowPlane(var.film, shown, converted);
      shown = converted;
    }
    buffers.pixels.push_back(shown);
  }
  return buffers;
}

// The first buffer of `product_frame` in `buffers` whose source is `source`.
// Empty when there is none.
std::span<const float> BufferOf(const ProductFrameState& product_frame,
                                const FrameBuffers& buffers,
                                contract::product::RenderVarSource source) {
  for (std::size_t index = 0; index < product_frame.slots.size(); ++index) {
    if (product_frame.slots.at(index).source == source) {
      return buffers.pixels.at(index);
    }
  }
  return {};
}

// The pixels of the color of `product_frame` in `buffers` that hold light. None
// when the product has no color.
std::optional<base::quantity::PixelCount> LitPixelsOf(
    const ProductFrameState& product_frame, const FrameBuffers& buffers) {
  for (std::size_t index = 0; index < product_frame.slots.size(); ++index) {
    const contract::product::BufferSlot& slot = product_frame.slots.at(index);
    if (slot.source == contract::product::RenderVarSource::kColor) {
      return image::CountLitPixels(buffers.pixels.at(index), slot.channels);
    }
  }
  return std::nullopt;
}

// Copies the first denoised buffer of `buffers`, the denoise's output,
// into the others.
void CopyDenoised(FrameBuffers& buffers) {
  const std::span<const float> output = buffers.denoised.front();
  for (std::vector<float>& other : std::span(buffers.denoised).subspan(1)) {
    std::ranges::copy(output, other.begin());
  }
}

// Denoises the color of `product_frame` with `denoiser`, into the denoised
// buffers of `buffers`. There is at least one. It is a phase of its own,
// "Denoising <file>". Returns its figures.
std::expected<contract::metric::DenoiseStatistics, Error> DenoiseFilm(
    const ProductFrameState& product_frame, FrameBuffers& buffers,
    image::Denoiser& denoiser) {
  using enum contract::product::RenderVarSource;
  const contract::product::RenderProduct& product = product_frame.product;
  const auto color = BufferOf(product_frame, buffers, kColor);
  const auto albedo = BufferOf(product_frame, buffers, kAlbedo);
  const auto normal = BufferOf(product_frame, buffers, kNormal);
  if (color.empty() || albedo.empty() || normal.empty() ||
      buffers.denoised.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInternal,
              std::format("{}: no buffer to denoise", product.file)));
  }
  const std::span<float> output = buffers.denoised.front();
  const base::quantity::PixelCount pixels(
      static_cast<std::uint64_t>(product.window.width()) *
      static_cast<std::uint64_t>(product.window.height()));
  base::diagnostic::ProgressPhase phase(
      std::format("Denoising {}", product.file), "pixels", pixels.Value());
  if (auto denoised = denoiser.Denoise(
          {
              .size = product.window.size(),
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
  return contract::metric::DenoiseStatistics{
      .time = phase.Finish(),
      .pixels = pixels,
      .device = "cpu",
  };
}

// Writes the file of `product_frame`'s product from `buffers`. The file records
// `time_code`, the time code of the frame, and `time_codes_per_second`, those
// of the stage. Returns the figures of the write, with its time and its IO.
std::expected<contract::metric::WriteStatistics, Error> Write(
    const ProductFrameState& product_frame, const FrameBuffers& buffers,
    std::optional<base::quantity::TimeCode> time_code,
    base::quantity::TimeCodesPerSecond time_codes_per_second) {
  const base::machine::IoMeter meter;
  const auto start = std::chrono::steady_clock::now();
  contract::product::RenderedProduct rendered{
      .product = &product_frame.product,
      .vars = {},
      .passes = product_frame.FoldedPasses(),
  };
  for (std::size_t index = 0; index < product_frame.product.vars.size();
       ++index) {
    rendered.vars.push_back({
        .var = &product_frame.product.vars.at(index),
        .pixels = buffers.pixels.at(index),
    });
  }
  const auto written =
      image::WriteProduct(rendered, time_code, time_codes_per_second);
  if (!written.has_value()) {
    return std::unexpected(written.error());
  }
  contract::metric::WriteStatistics statistics{
      .time = std::chrono::steady_clock::now() - start,
      .files = contract::metric::WrittenFileCount(1),
      .bytes = written->bytes,
      .vars =
          contract::metric::WrittenVarCount(product_frame.product.vars.size()),
      .channels = base::quantity::ChannelCount(
          static_cast<std::uint32_t>(written->channels)),
      .compression = std::string(base::bridge::oiio::kExrCompression),
      .io = meter.Read(),
  };
  UMBRA_LOG_INFO(kCluster, "Wrote {}", product_frame.product.file);
  return statistics;
}

}  // namespace

std::expected<ProductReport, Error> WriteImage(ProductFrameState& product_frame,
                                               const WrittenFrame& frame,
                                               RunDenoiser& denoiser) {
  FrameBuffers buffers =
      BuffersOf(product_frame, product_frame.product_film->film());
  ProductReport report{
      .file = product_frame.product.file,
      .pixels = base::quantity::PixelCount(
          static_cast<std::uint64_t>(product_frame.product.window.width()) *
          static_cast<std::uint64_t>(product_frame.product.window.height())),
      .lit_pixels = LitPixelsOf(product_frame, buffers),
      .samples_per_pixel = product_frame.product.samples_per_pixel,
      .passes = product_frame.FoldedPasses(),
      .films = product_frame.product_film->films(),
      .denoise = std::nullopt,
      .write = {},
  };
  if (HasDenoisedVar(product_frame)) {
    const auto made = denoiser.Get();
    if (!made.has_value()) {
      return std::unexpected(made.error());
    }
    auto denoised = DenoiseFilm(product_frame, buffers, **made);
    if (!denoised.has_value()) {
      return std::unexpected(denoised.error());
    }
    report.denoise = *std::move(denoised);
  }
  product_frame.figures.folded = product_frame.product_film->folded();
  product_frame.figures.passes_folded = product_frame.FoldedPasses();
  product_frame.figures.films = product_frame.product_film->films();
  auto written = Write(product_frame, buffers, frame.time_code,
                       frame.time_codes_per_second);
  if (!written.has_value()) {
    return std::unexpected(written.error());
  }
  report.write = *std::move(written);
  return report;
}

FrameWrite::FrameWrite(
    const WrittenFrame& frame,
    std::vector<std::unique_ptr<ProductFrameState>> product_frames,
    RunDenoiser& denoiser, const FrameWriting& writing)
    : product_frames_(std::move(product_frames)),
      release_(base::quantity::ProductCount(
          static_cast<std::uint32_t>(product_frames_.size()))),
      kept_(frame.kept) {
  thread_ = std::jthread([this, frame, &denoiser, writing] {
    base::thread::ConfigureThread("write");
    if (writing) {
      writing(frame.frame);
    }
    WriteAll(frame, denoiser);
    ended_ = std::chrono::steady_clock::now();
    done_.store(true, std::memory_order_release);
  });
}

checkpoint::CheckpointFrame FrameWrite::CheckpointOfFailed(
    std::optional<base::quantity::TimeCode> time_code) {
  for (std::size_t index = 0; index < reports_.size(); ++index) {
    product_frames_.at(index)->product_film = nullptr;
  }
  return CheckpointOf(time_code, product_frames_);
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
  if (frame.save_in != nullptr) {
    result_ =
        frame.save_in->WriteNow(CheckpointOf(frame.time_code, product_frames_));
    if (!result_.has_value()) {
      return;
    }
    kept_ = Kept::kYes;
  }
  for (base::quantity::ProductIndex index;
       index.Position() < product_frames_.size(); ++index) {
    ProductFrameState& product_frame = *product_frames_.at(index.Position());
    auto finished = WriteImage(product_frame, frame, denoiser);
    if (!finished.has_value()) {
      result_ = std::unexpected(finished.error());
      return;
    }
    reports_.push_back(*std::move(finished));
    figures_.push_back(product_frame.figures);
    release_.Free(index);
  }
}

}  // namespace umbra::coordinator::run
