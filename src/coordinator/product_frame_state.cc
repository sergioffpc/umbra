// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a product frame's state is made, checkpointed and resumed: see
// product_frame_state.h.
//
// 1. A product film lays out, after its count plane, which holds each
//    pixel's count of samples, one plane per render buffer a device renders
//    (render::LayoutOf), in the order of its slots; the denoise's buffers
//    have none, made on the host once the frame is whole.
// 2. A checkpoint copies the count plane and each var's plane of the
//    current film, naming each plane as the render delegate's checkpoint
//    does: its var's name, or its AOV's for an input of the denoise. A
//    product frame whose films have not started yet keeps the checkpoint it
//    resumes from.
// 3. A resume checks the checkpoint's product against the scene's: its
//    file, samples per pixel, data window and planes, what each holds
//    included: a plane of RGB is never merged into one of XYZ. Its ledger then
//    hands out only the passes the checkpoint lacks, and its film starts as the
//    checkpoint's counts and means, each in its plane.

#include "product_frame_state.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/coordinator/pass_ledger.h"
#include "umbra/core/error.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/render/buffer_layout.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/film_color.h"
#include "umbra/render/render_product.h"
#include "umbra/render/render_vars.h"

namespace umbra::coordinator {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The film of `product`, the `index`th product of frame `frame`, ready to
// hand out; its films are given when the frame starts. Fails with
// kInvalidArgument when the product has no film layout (device::PlanFilm):
// more vars than a film holds, or more samples per pixel than it counts.
std::expected<std::unique_ptr<ProductFrameState>, Error> FilmOf(
    render::RenderProduct product, std::uint32_t frame, std::size_t index) {
  auto film = std::make_unique<ProductFrameState>();
  film->product = std::move(product);
  film->slots = render::LayoutOf(film->product).slots;
  std::vector<device::FilmVar> planes;
  for (const render::BufferSlot& slot : film->slots) {
    if (const auto rendered = render::RenderVarOf(slot.source).rendered) {
      planes.push_back({
          .source = *rendered,
          .pixels = {},
          .channels = slot.channels,
          .fold = slot.fold,
      });
    }
  }
  device::FrameParameters parameters;
  parameters.image = render::ImageOf(film->product);
  parameters.samples_per_pixel = film->product.samples_per_pixel;
  parameters.vars = planes;
  const auto planned = device::PlanFilm(parameters);
  if (!planned.has_value()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("{}: more vars than a film holds, or more samples per "
                    "pixel than it counts ({})",
                    film->product.file, device::kMostSamplesCounted)));
  }
  film->layout = *planned;
  film->ledger = std::make_unique<PassLedger>(film->product.samples_per_pixel);
  film->figures.file = film->product.file;
  film->figures.frame = frame;
  film->figures.product = static_cast<std::uint32_t>(index);
  return film;
}

// The pixels of `product`'s data window.
std::size_t PixelsOf(const render::RenderProduct& product) {
  return static_cast<std::size_t>(product.window.width()) *
         static_cast<std::size_t>(product.window.height());
}

// One plane of a product frame's film: the slot of the render buffer it
// holds, by its index among the product's slots, and where it lies.
struct SlotPlane {
  std::size_t slot = 0;
  device::FilmPlane plane;
};

// The planes of `film`'s film, one per slot a device renders, in order.
std::vector<SlotPlane> PlanesOf(const ProductFrameState& film) {
  std::vector<SlotPlane> planes;
  std::size_t plane = 0;
  for (std::size_t slot = 0; slot < film.slots.size(); ++slot) {
    if (render::RenderVarOf(film.slots.at(slot).source).rendered.has_value()) {
      planes.push_back({.slot = slot, .plane = film.layout.storage.at(plane)});
      ++plane;
    }
  }
  return planes;
}

// The name a checkpoint gives the var of the `slot`th render buffer of
// `film`'s product, as the render delegate's does: its var's, or, for an
// input of the denoise that no var holds, its AOV's.
std::string CheckpointVarName(const ProductFrameState& film, std::size_t slot) {
  return slot < film.product.vars.size()
             ? film.product.vars.at(slot).name
             : std::string(
                   render::RenderVarOf(film.slots.at(slot).source).name);
}

// What the plane of the `slot`th render buffer of `film`'s product holds.
render::FilmValue FilmValueOf(const ProductFrameState& film, std::size_t slot) {
  return render::RenderVarOf(film.slots.at(slot).source).film;
}

// Keeps in `out` the count plane and the vars' planes of `film`'s product
// frame from `folded`, its current film; zeros when `folded` is empty, a
// film of no pass.
void KeepPlanes(const ProductFrameState& film, std::span<const float> folded,
                render::CheckpointProduct& out) {
  const std::size_t pixels = PixelsOf(film.product);
  out.samples = std::vector<float>(pixels, 0.0F);
  if (!folded.empty()) {
    std::ranges::copy(folded.first(pixels), out.samples.begin());
  }
  for (const SlotPlane& plane : PlanesOf(film)) {
    const std::size_t floats = pixels * plane.plane.channels;
    render::CheckpointVar& var = out.vars.emplace_back(render::CheckpointVar{
        .name = CheckpointVarName(film, plane.slot),
        .channels = plane.plane.channels,
        .value = FilmValueOf(film, plane.slot),
        .means = std::vector<float>(floats, 0.0F),
    });
    if (!folded.empty()) {
      std::ranges::copy(
          folded.subspan(static_cast<std::size_t>(plane.plane.offset), floats),
          var.means.begin());
    }
  }
}

// `film`'s product frame as a checkpoint holds it: its current film, with
// the passes folded into it, read between two folds; the checkpoint's it
// resumes from, when its films have not started yet; no pass otherwise.
render::CheckpointProduct CheckpointProductOf(const ProductFrameState& film) {
  const render::RenderProduct& product = film.product;
  render::CheckpointProduct out{
      .file = product.file,
      .resolution = product.resolution,
      .data_origin = {product.window.x_min, product.window.y_min},
      .data_size = {product.window.width(), product.window.height()},
      .samples_per_pixel = product.samples_per_pixel,
      .ranges = {},
      .samples = {},
      .vars = {},
  };
  if (film.fold == nullptr && film.resumed != nullptr) {
    out.ranges = film.resumed->ranges;
    out.samples = film.resumed->samples;
    out.vars = film.resumed->vars;
    return out;
  }
  std::span<const float> folded;
  if (film.fold != nullptr) {
    out.ranges = film.fold->folded();
    folded = film.fold->film();
  }
  KeepPlanes(film, out.ranges.passes() > 0 ? folded : std::span<const float>(),
             out);
  return out;
}

}  // namespace

std::expected<std::vector<std::unique_ptr<ProductFrameState>>, Error> FilmsOf(
    std::vector<render::RenderProduct> products, std::uint32_t frame) {
  std::vector<std::unique_ptr<ProductFrameState>> films;
  for (std::size_t index = 0; index < products.size(); ++index) {
    auto film = FilmOf(std::move(products.at(index)), frame, index);
    if (!film.has_value()) {
      return std::unexpected(film.error());
    }
    films.push_back(*std::move(film));
  }
  return films;
}

render::CheckpointFrame CheckpointOf(
    std::optional<double> time_code,
    const std::vector<std::unique_ptr<ProductFrameState>>& films) {
  render::CheckpointFrame frame{
      .time_code = time_code,
      .products = {},
      .files = {},
  };
  for (const std::unique_ptr<ProductFrameState>& film : films) {
    frame.products.push_back(CheckpointProductOf(*film));
  }
  return frame;
}

Error NotResumable(std::string_view why) {
  return {ErrorCode::kFailedPrecondition,
          std::format("the checkpoint cannot be resumed: {}", why)};
}

std::string HeldPasses(const render::CheckpointFrame& frame) {
  std::string held;
  for (std::size_t index = 0; index < frame.products.size(); ++index) {
    const render::CheckpointProduct& product = frame.products.at(index);
    held += std::format(
        "{}{} of the {} passes of {}", index == 0 ? "" : ", ",
        product.ranges.passes(), product.samples_per_pixel,
        product.file.empty() ? std::format("product {}", index) : product.file);
  }
  return held;
}

std::expected<void, Error> Resume(ProductFrameState& film,
                                  const render::CheckpointProduct& resumed) {
  if (resumed.ranges.passes() == 0) {
    return {};
  }
  const render::RenderProduct& product = film.product;
  const std::vector<SlotPlane> planes = PlanesOf(film);
  const std::size_t pixels = PixelsOf(product);
  const std::array<std::int32_t, 2> size{
      product.window.width(),
      product.window.height(),
  };
  bool matches =
      resumed.file == product.file &&
      resumed.samples_per_pixel == product.samples_per_pixel &&
      resumed.data_size == size && resumed.samples.size() == pixels &&
      resumed.vars.size() == planes.size() &&
      (resumed.ranges.ranges().empty() ||
       resumed.ranges.ranges().back().end <= product.samples_per_pixel);
  for (std::size_t index = 0; matches && index < planes.size(); ++index) {
    const render::CheckpointVar& var = resumed.vars.at(index);
    const device::FilmPlane& plane = planes.at(index).plane;
    matches = var.channels == plane.channels &&
              var.value == FilmValueOf(film, planes.at(index).slot) &&
              var.means.size() == pixels * plane.channels;
  }
  if (!matches) {
    return std::unexpected(NotResumable(
        std::format("its product {} is not the scene's: its file, samples, "
                    "data window or vars changed, or what its films hold",
                    product.file)));
  }
  film.resumed = &resumed;
  film.ledger =
      std::make_unique<PassLedger>(product.samples_per_pixel, resumed.ranges);
  return {};
}

std::vector<float> ResumedFilmOf(const ProductFrameState& film) {
  std::vector<float> floats(static_cast<std::size_t>(film.layout.floats), 0.0F);
  std::ranges::copy(film.resumed->samples, floats.begin());
  const std::vector<SlotPlane> planes = PlanesOf(film);
  for (std::size_t index = 0; index < planes.size(); ++index) {
    const std::vector<float>& means = film.resumed->vars.at(index).means;
    std::ranges::copy(
        means, floats.begin() +
                   static_cast<std::ptrdiff_t>(planes.at(index).plane.offset));
  }
  return floats;
}

}  // namespace umbra::coordinator
