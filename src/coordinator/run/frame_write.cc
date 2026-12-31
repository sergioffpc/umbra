// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node writes the products of a frame. See
// src/coordinator/run/frame_write.h. A frame that is left unfinished is saved
// in its checkpoint first. Then, for each product:
//
// 1. Find the pixels of each render buffer of the product:
//    a. A buffer that a device rendered is a plane of the product film. It is
//       read where it lies.
//    b. A plane of light is converted from CIE XYZ to ACEScg, into memory of
//       its own (include/umbra/coordinator/image/film_color.h). The film itself
//       stays as it is, since a checkpoint needs it if the write fails.
//    c. A buffer that no device renders, as of an lpe var, has memory of its
//       own, all 0.
// 2. Count the pixels of the color that hold light, and measure its mean
//    luminance, for the frame's report
//    (include/umbra/coordinator/image/lit_pixels.h).
// 3. Write the file, and measure its time and its IO.
// 4. Free the product film.

#include "frame_write.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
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
#include "umbra/base/machine/io_wait.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/base/thread/thread_setup.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/image/film_color.h"
#include "umbra/coordinator/image/lit_pixels.h"
#include "umbra/coordinator/image/product_file.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/shared/film/film_layout.h"
#include "umbra/shared/metric/frame_counts.h"
#include "umbra/shared/metric/frame_statistics.h"
#include "umbra/shared/product/buffer_layout.h"
#include "umbra/shared/product/film_value.h"
#include "umbra/shared/product/render_product.h"
#include "umbra/shared/product/render_vars.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::core::Error;

// The pixels of each render buffer of a product, for its file.
struct FrameBuffers {
  // One per slot, in slot order.
  std::vector<std::span<const float>> pixels;
  // The memory of the buffers that no device renders, all 0.
  std::vector<std::vector<float>> unrendered;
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
  buffers.unrendered.reserve(product_frame.slots.size());
  buffers.converted.reserve(product_frame.slots.size());
  std::size_t plane = 0;
  for (const shared::product::BufferSlot& slot : product_frame.slots) {
    const std::size_t floats = pixels * slot.channels.Value();
    const shared::product::RenderVarTraits& var =
        shared::product::RenderVarOf(slot.source);
    if (!var.rendered.has_value()) {
      buffers.pixels.emplace_back(
          buffers.unrendered.emplace_back(floats, 0.0F));
      continue;
    }
    const shared::film::FilmPlane& placed =
        product_frame.layout.storage.at(plane);
    ++plane;
    std::span<const float> shown =
        planes.subspan(placed.offset.Position(), floats);
    if (var.film != shared::product::FilmValue::kAsShown) {
      std::vector<float>& converted = buffers.converted.emplace_back(floats);
      image::ShowPlane(var.film, shown, converted);
      shown = converted;
    }
    buffers.pixels.push_back(shown);
  }
  return buffers;
}

// The figures of the color of `product_frame` in `buffers`: its lit pixels and
// its mean luminance. None when the product has no color.
std::optional<image::ColorFigures> ColorFiguresOf(
    const ProductFrameState& product_frame, const FrameBuffers& buffers) {
  for (std::size_t index = 0; index < product_frame.slots.size(); ++index) {
    const shared::product::BufferSlot& slot = product_frame.slots.at(index);
    if (slot.source == shared::product::RenderVarSource::kColor) {
      return image::MeasureColor(buffers.pixels.at(index), slot.channels);
    }
  }
  return std::nullopt;
}

// Writes the file of `product_frame`'s product from `buffers`. The file records
// `time_code`, the time code of the frame, and `time_codes_per_second`, those
// of the stage. Returns the figures of the write, with its time and its IO.
std::expected<shared::metric::WriteStatistics, Error> Write(
    const ProductFrameState& product_frame, const FrameBuffers& buffers,
    std::optional<base::quantity::TimeCode> time_code,
    base::quantity::TimeCodesPerSecond time_codes_per_second) {
  const base::machine::IoMeter meter;
  const auto start = std::chrono::steady_clock::now();
  shared::product::RenderedProduct rendered{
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
  shared::metric::WriteStatistics statistics{
      .time = std::chrono::steady_clock::now() - start,
      .files = shared::metric::WrittenFileCount(1),
      .bytes = written->bytes,
      .vars =
          shared::metric::WrittenVarCount(product_frame.product.vars.size()),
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
                                               const WrittenFrame& frame) {
  const FrameBuffers buffers =
      BuffersOf(product_frame, product_frame.product_film->film());
  const std::optional<image::ColorFigures> color =
      ColorFiguresOf(product_frame, buffers);
  ProductReport report{
      .file = product_frame.product.file,
      .pixels = base::quantity::PixelCount(
          static_cast<std::uint64_t>(product_frame.product.window.width()) *
          static_cast<std::uint64_t>(product_frame.product.window.height())),
      .lit_pixels = color.transform(
          [](const image::ColorFigures& figures) { return figures.lit; }),
      .mean_luminance = color.transform([](const image::ColorFigures& figures) {
        return figures.mean_luminance;
      }),
      .samples_per_pixel = product_frame.product.samples_per_pixel,
      .passes = product_frame.FoldedPasses(),
      .films = product_frame.product_film->films(),
      .write = {},
  };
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
    const FrameWriting& writing)
    : product_frames_(std::move(product_frames)),
      release_(base::quantity::ProductCount(
          static_cast<std::uint32_t>(product_frames_.size()))),
      kept_(frame.kept) {
  thread_ = std::jthread([this, frame, writing] {
    base::thread::ConfigureThread("write");
    if (writing) {
      writing(frame.frame);
    }
    WriteAll(frame);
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

void FrameWrite::WriteAll(const WrittenFrame& frame) {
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
    auto finished = WriteImage(product_frame, frame);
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
