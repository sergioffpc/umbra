// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the state of a product frame is made, goes into a checkpoint and comes
// back from one. See src/coordinator/run/product_frame_state.h.
//
// 1. The layout. The film starts with its count plane, which says how many
//    samples each pixel holds. One plane follows for each render buffer that a
//    device renders, in the order of the slots. The denoised images have none,
//    since the coordinator node makes them once the frame is whole.
// 2. Into a checkpoint. The count plane and each other plane of the current
//    buffer are copied, each with its name. A product frame that has not
//    started may itself come from a checkpoint. Then what that one holds of it
//    is copied over.
// 3. Out of a checkpoint. The product of the checkpoint is compared with the
//    scene's: its file, its samples per pixel, the size of its data window, and
//    its planes. What the numbers of a plane mean is compared too. A plane of
//    light in RGB must not mix with one in CIE XYZ. Then the ledger starts with
//    the passes of the checkpoint folded, and the film with its counts and
//    means.
// 4. A run that stops at a pass gives the ledger only the passes before it. The
//    ledger then runs out there, as it does after the last pass.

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

#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/product_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/pass/pass_ledger.h"
#include "umbra/contract/product/buffer_layout.h"
#include "umbra/contract/product/film_value.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/product/render_vars.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The state of `product`, the `index`th product of frame `frame`, ready to
// hand out. Its product film comes when the frame starts. Fails with
// kInvalidArgument when the product has no film layout
// (contract::film::PlanFilm). Then the product has more vars than a film holds,
// or more samples per pixel than a film counts.
std::expected<std::unique_ptr<ProductFrameState>, Error> ProductFrameOf(
    contract::product::RenderProduct product, base::quantity::FrameIndex frame,
    base::quantity::ProductIndex index) {
  auto product_frame = std::make_unique<ProductFrameState>();
  product_frame->product = std::move(product);
  product_frame->slots =
      contract::product::LayoutOf(product_frame->product).slots;
  std::vector<contract::product::FilmVar> planes;
  for (const contract::product::BufferSlot& slot : product_frame->slots) {
    if (const auto rendered =
            contract::product::RenderVarOf(slot.source).rendered) {
      planes.push_back({
          .source = *rendered,
          .pixels = {},
          .channels = slot.channels,
          .fold = slot.fold,
      });
    }
  }
  contract::product::FrameParameters parameters;
  parameters.image = contract::product::ImageOf(product_frame->product);
  parameters.samples_per_pixel = product_frame->product.samples_per_pixel;
  parameters.vars = planes;
  const auto planned = contract::film::PlanFilm(parameters);
  if (!planned.has_value()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("{}: more vars than a film holds, or more samples per "
                    "pixel than it counts ({})",
                    product_frame->product.file,
                    contract::film::kMostSamplesCounted)));
  }
  product_frame->layout = *planned;
  product_frame->figures.file = product_frame->product.file;
  product_frame->figures.frame = frame;
  product_frame->figures.product = index;
  return product_frame;
}

// The number of pixels in `product`'s data window.
std::size_t PixelsOf(const contract::product::RenderProduct& product) {
  return static_cast<std::size_t>(product.window.width()) *
         static_cast<std::size_t>(product.window.height());
}

// One plane of a product frame's film: the slot of the render buffer it
// holds, by index among the product's slots, and where the plane lies.
struct SlotPlane {
  std::size_t slot = 0;
  contract::film::FilmPlane plane;
};

// The planes of `product_frame`'s film, one per slot a device renders, in slot
// order.
std::vector<SlotPlane> PlanesOf(const ProductFrameState& product_frame) {
  std::vector<SlotPlane> planes;
  std::size_t plane = 0;
  for (std::size_t slot = 0; slot < product_frame.slots.size(); ++slot) {
    if (contract::product::RenderVarOf(product_frame.slots.at(slot).source)
            .rendered.has_value()) {
      planes.push_back(
          {.slot = slot, .plane = product_frame.layout.storage.at(plane)});
      ++plane;
    }
  }
  return planes;
}

// The name that a checkpoint gives the plane of the `slot`th render buffer of
// `product_frame`'s product. It is the name of the render var. An image that
// only the denoise needs belongs to no render var, and takes the name that
// Hydra gives it.
std::string CheckpointVarName(const ProductFrameState& product_frame,
                              std::size_t slot) {
  return slot < product_frame.product.vars.size()
             ? product_frame.product.vars.at(slot).name
             : std::string(contract::product::RenderVarOf(
                               product_frame.slots.at(slot).source)
                               .name);
}

// What the plane of the `slot`th render buffer of `product_frame`'s product
// holds: the var's own channels, or light as CIE XYZ
// (contract::product::FilmValue).
contract::product::FilmValue FilmValueOf(const ProductFrameState& product_frame,
                                         std::size_t slot) {
  return contract::product::RenderVarOf(product_frame.slots.at(slot).source)
      .film;
}

// Copies into `out` the count plane and the var planes of `product_frame`'s
// product frame from `folded`, its current buffer. Writes zeros when `folded`
// is empty, a film of no pass.
void KeepPlanes(const ProductFrameState& product_frame,
                std::span<const float> folded,
                checkpoint::CheckpointProduct& out) {
  const std::size_t pixels = PixelsOf(product_frame.product);
  out.samples = std::vector<float>(pixels, 0.0F);
  if (!folded.empty()) {
    std::ranges::copy(folded.first(pixels), out.samples.begin());
  }
  for (const SlotPlane& plane : PlanesOf(product_frame)) {
    const std::size_t floats = pixels * plane.plane.channels.Value();
    checkpoint::CheckpointVar& var =
        out.vars.emplace_back(checkpoint::CheckpointVar{
            .name = CheckpointVarName(product_frame, plane.slot),
            .channels = plane.plane.channels,
            .value = FilmValueOf(product_frame, plane.slot),
            .means = std::vector<float>(floats, 0.0F),
        });
    if (!folded.empty()) {
      std::ranges::copy(folded.subspan(plane.plane.offset.Position(), floats),
                        var.means.begin());
    }
  }
}

// `product_frame`'s product frame as a checkpoint holds it:
// - its current buffer, with the passes folded into it, read between two
//   folds;
// - the checkpoint it resumes from, when its product film has not started;
// - no pass otherwise.
checkpoint::CheckpointProduct CheckpointProductOf(
    const ProductFrameState& product_frame) {
  const contract::product::RenderProduct& product = product_frame.product;
  checkpoint::CheckpointProduct out{
      .file = product.file,
      .resolution = product.resolution,
      .data_origin = {product.window.first.x(), product.window.first.y()},
      .data_size = {product.window.width(), product.window.height()},
      .samples_per_pixel = product.samples_per_pixel,
      .ranges = {},
      .view =
          {
              .world_to_camera = product.world_to_camera,
              .world_to_ndc = product.world_to_ndc,
              .pixel_aspect_ratio = double{product.file_pixel_aspect_ratio},
          },
      .samples = {},
      .vars = {},
  };
  if (product_frame.product_film == nullptr &&
      product_frame.resumed != nullptr) {
    out.ranges = product_frame.resumed->ranges;
    out.samples = product_frame.resumed->samples;
    out.vars = product_frame.resumed->vars;
    return out;
  }
  std::span<const float> folded;
  if (product_frame.product_film != nullptr) {
    out.ranges = product_frame.product_film->folded();
    folded = product_frame.product_film->film();
  }
  KeepPlanes(product_frame,
             !out.ranges.IsEmpty() ? folded : std::span<const float>(), out);
  return out;
}

// Whether `ranges`, a checkpoint's passes, lie in the image of `product`, with
// no pass past the product's last. Its image tiles may hold different passes:
// some every pass, some a few, some none.
bool IsOfTheImage(const contract::film::ZonePasses& ranges,
                  const contract::product::RenderProduct& product) {
  const contract::product::Zone image =
      contract::product::WholeImageOf(product.window);
  const base::quantity::PassIndex end =
      base::quantity::PassIndex() +
      base::quantity::PassesOf(product.samples_per_pixel);
  return std::ranges::all_of(
      ranges.zones(), [image, end](const contract::film::ZoneRanges& held) {
        return image.first <= held.zone.first && held.zone.end <= image.end &&
               held.ranges.ranges().back().end <= end;
      });
}

// The film that `product_frame` starts from when it is resumed: the
// checkpoint's counts and means, each in its plane.
std::vector<float> ResumedFilmOf(const ProductFrameState& product_frame) {
  std::vector<float> floats(
      static_cast<std::size_t>(product_frame.layout.floats.Value()), 0.0F);
  std::ranges::copy(product_frame.resumed->samples, floats.begin());
  const std::vector<SlotPlane> planes = PlanesOf(product_frame);
  for (std::size_t index = 0; index < planes.size(); ++index) {
    const std::vector<float>& means =
        product_frame.resumed->vars.at(index).means;
    std::ranges::copy(
        means, floats.begin() + static_cast<std::ptrdiff_t>(
                                    planes.at(index).plane.offset.Position()));
  }
  return floats;
}

}  // namespace

std::expected<std::vector<std::unique_ptr<ProductFrameState>>, Error>
ProductFramesOf(std::vector<contract::product::RenderProduct> products,
                base::quantity::FrameIndex frame) {
  std::vector<std::unique_ptr<ProductFrameState>> product_frames;
  for (base::quantity::ProductIndex index; index.Position() < products.size();
       ++index) {
    auto product_frame =
        ProductFrameOf(std::move(products.at(index.Position())), frame, index);
    if (!product_frame.has_value()) {
      return std::unexpected(product_frame.error());
    }
    product_frames.push_back(*std::move(product_frame));
  }
  return product_frames;
}

checkpoint::CheckpointFrame CheckpointOf(
    std::optional<base::quantity::TimeCode> time_code,
    const std::vector<std::unique_ptr<ProductFrameState>>& product_frames) {
  checkpoint::CheckpointFrame frame{
      .time_code = time_code,
      .products = {},
      .files = {},
  };
  for (const std::unique_ptr<ProductFrameState>& product_frame :
       product_frames) {
    frame.products.push_back(CheckpointProductOf(*product_frame));
  }
  return frame;
}

Error NotResumable(std::string_view why) {
  return {ErrorCode::kFailedPrecondition,
          std::format("the checkpoint cannot be resumed: {}", why)};
}

std::string HeldPasses(const checkpoint::CheckpointFrame& frame) {
  std::string held;
  for (std::size_t index = 0; index < frame.products.size(); ++index) {
    const checkpoint::CheckpointProduct& product = frame.products.at(index);
    held += std::format(
        "{}{} of the {} passes of {}", index == 0 ? "" : ", ",
        checkpoint::LeastPassesOf(product), product.samples_per_pixel,
        product.file.empty() ? std::format("product {}", index) : product.file);
  }
  return held;
}

std::expected<void, Error> Resume(
    ProductFrameState& product_frame,
    std::shared_ptr<const checkpoint::CheckpointProduct> resumed) {
  if (resumed->ranges.IsEmpty()) {
    return {};
  }
  const contract::product::RenderProduct& product = product_frame.product;
  const std::vector<SlotPlane> planes = PlanesOf(product_frame);
  const std::size_t pixels = PixelsOf(product);
  const std::array<std::int32_t, 2> size{
      product.window.width(),
      product.window.height(),
  };
  bool matches = resumed->file == product.file &&
                 resumed->samples_per_pixel == product.samples_per_pixel &&
                 resumed->data_size == size &&
                 resumed->samples.size() == pixels &&
                 resumed->vars.size() == planes.size() &&
                 IsOfTheImage(resumed->ranges, product);
  for (std::size_t index = 0; matches && index < planes.size(); ++index) {
    const checkpoint::CheckpointVar& var = resumed->vars.at(index);
    const contract::film::FilmPlane& plane = planes.at(index).plane;
    matches = var.channels == plane.channels &&
              var.value == FilmValueOf(product_frame, planes.at(index).slot) &&
              var.means.size() == pixels * plane.channels.Value();
  }
  if (!matches) {
    return std::unexpected(NotResumable(
        std::format("its product {} is not the scene's: its file, samples, "
                    "data window or vars changed, or what its films hold",
                    product.file)));
  }
  product_frame.product.world_to_camera = resumed->view.world_to_camera;
  product_frame.product.world_to_ndc = resumed->view.world_to_ndc;
  product_frame.product.file_pixel_aspect_ratio =
      static_cast<float>(resumed->view.pixel_aspect_ratio);
  product_frame.resumed = std::move(resumed);
  return {};
}

base::quantity::PassCount PassesAsked(
    base::quantity::SampleCount samples_per_pixel,
    std::optional<base::quantity::PassCount> to_pass) {
  const base::quantity::PassCount all =
      base::quantity::PassesOf(samples_per_pixel);
  return std::min(all, to_pass.value_or(all));
}

void HandOut(ProductFrameState& product_frame,
             std::optional<base::quantity::PassCount> to_pass,
             contract::metric::DeviceKind kind) {
  const base::quantity::PassCount end =
      PassesAsked(product_frame.product.samples_per_pixel, to_pass);
  const contract::film::PassBatch until_end{
      .first = base::quantity::PassIndex(),
      .end = base::quantity::PassIndex() + end,
  };
  product_frame.zone =
      contract::product::WholeImageOf(product_frame.product.window);
  // A CPU run's ledger has one zone, the whole image, from which TakeZone cuts
  // zones sized by rate. A GPU run's ledger has zones of kGpuZoneImageTiles.
  const bool on_cpus = kind == contract::metric::DeviceKind::kCpu;
  product_frame.zones =
      on_cpus ? std::vector{product_frame.zone}
              : contract::product::ZonesOf(
                    product_frame.zone, contract::product::kGpuZoneImageTiles);
  product_frame.blocks = on_cpus ? ProductFrameState::Blocks::kZones
                                 : ProductFrameState::Blocks::kByRate;
  const contract::film::ZonePasses held = product_frame.resumed != nullptr
                                              ? product_frame.resumed->ranges
                                              : contract::film::ZonePasses();
  // Each image tile ends with the passes it holds and those asked.
  contract::film::ZonePasses ends_with(product_frame.zone,
                                       contract::film::PassRanges{until_end});
  ends_with.Add(contract::film::Without(held, ends_with));
  product_frame.wanted =
      contract::film::LeastPasses(ends_with, product_frame.zone);
  product_frame.ledger = std::make_unique<contract::pass::PassLedger>(
      base::quantity::SamplesIn(end), product_frame.zones, held);
}

std::expected<void, Error> StartFilm(
    ProductFrameState& product_frame,
    std::vector<contract::film::ProductFilm>& product_films) {
  const std::size_t index = product_frame.figures.product.Position();
  if (index >= product_films.size()) {
    return std::unexpected(
        Error(ErrorCode::kInternal,
              std::format("no film is reserved for product {}", index)));
  }
  product_frame.product_film = &product_films.at(index);
  auto started = product_frame.product_film->Start(product_frame.layout);
  if (started.has_value() && product_frame.resumed != nullptr) {
    started = product_frame.product_film->Resume(product_frame.resumed->ranges,
                                                 ResumedFilmOf(product_frame));
  }
  if (!started.has_value()) {
    return std::unexpected(Error(
        ErrorCode::kInternal, std::format("{}: {}", product_frame.product.file,
                                          started.error().message())));
  }
  return {};
}

}  // namespace umbra::coordinator::run
