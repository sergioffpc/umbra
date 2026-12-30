// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The state of one product frame on the coordinator node. A product frame is
// one image file of one frame
// (include/umbra/coordinator/run/coordinator_node.h). Its state holds:
//
// - the product, with all that its file needs;
// - the ledger, which says where each pass is
//   (include/umbra/contract/pass/pass_ledger.h);
// - the product film, in which the coordinator node adds up what the render
//   nodes send (include/umbra/contract/film/product_film.h).
//
// The render nodes and the coordinator node lay the numbers of a film out in
// the same way (contract::film::PlanFilm). So a film that arrives folds number
// by number. frame_passes.h hands out the passes and folds the films, and
// frame_write.h writes the product once it is whole.
//
// To a checkpoint and back. A checkpoint is a file from which the run can go on
// after its process has ended
// (include/umbra/coordinator/checkpoint/checkpoint.h). This file makes the
// checkpoint's content from the product frames: from each, the film so far and
// the passes in it. A resumed run takes the other way. It gives each product
// frame the film and the passes of the checkpoint, and the ledger hands out
// only the passes that are missing. First it checks that the checkpoint's
// product is the one that the scene describes: the same file, size, samples and
// vars. A film of another size, or of other vars, could not fold with the films
// that come.

#pragma once

#include <chrono>
#include <cmath>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/product_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/pass/pass_ledger.h"
#include "umbra/contract/product/buffer_layout.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/product_progress.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// The state of one product frame, as the file's description says.
struct ProductFrameState {
  // The render product, as its file is written.
  contract::product::RenderProduct product;
  // What each render buffer of the product holds, and in how many channels
  // (contract::product::LayoutOf). The render vars of the product come first.
  // Then come the images that only the denoise needs.
  std::vector<contract::product::BufferSlot> slots;
  // How the film lays out its planes, one for each slot that a device renders,
  // in the order of the slots (include/umbra/contract/film/film_layout.h).
  contract::film::FilmLayout layout;
  // Where each pass of the product is: not handed out yet, held by a
  // render node, returned, or folded. HandOut makes it.
  std::unique_ptr<contract::pass::PassLedger> ledger;
  // The zone of the whole image of the product's window
  // (include/umbra/contract/product/image_tiles.h). HandOut sets it.
  contract::product::Zone zone;
  // The path along which the image tiles of the product's window are
  // numbered, from the settings' umbra:imageTileOrder. A zone names its image
  // tiles by those numbers, so the product film finds the pixels of a film's
  // zones with it (include/umbra/contract/film/zone_pixels.h). HandOut sets
  // it.
  contract::product::ImageTileOrder image_tile_order =
      contract::product::ImageTileOrder::kHilbert;
  // The image tiles of the first zone that a render node with no rate yet
  // gets (FramePasses::TakeZone): kCpuZoneImageTiles in a run on CPU devices,
  // and kGpuZoneImageTiles in a run on GPUs, whose wave a zone of that size
  // fills with 16 of its passes. HandOut sets it.
  base::quantity::ImageTileCount first_zone;
  // The product film, whose memory serves the whole run. Null while the write
  // of the frame before still reads from it.
  contract::film::ProductFilm* UMBRA_NULLABLE product_film = nullptr;
  // The product of the checkpoint that this product frame goes on from. Null
  // when it starts with no pass.
  std::shared_ptr<const checkpoint::CheckpointProduct> resumed;
  // How many passes the product holds once this run is done with the frame. It
  // is every pass, unless the run stops the frame at an earlier one (HandOut).
  base::quantity::PassCount wanted;
  // What has been folded, with the product's file, frame and index.
  ProductFrameFigures figures;
  // The passes of the partial film that is arriving, in each zone, from its
  // header. Only one film of a product arrives at a time (ProductFilm).
  contract::film::ZonePasses arriving;
  // When the coordinator node let the last film come (kFilmSend), on its clock,
  // and how long the chunks of that film have taken to fold so far. The cost of
  // the film comes from both (include/umbra/coordinator/run/film_interval.h).
  std::chrono::steady_clock::time_point granted;
  std::chrono::duration<double> folding{0.0};
  // Whether every render node was sent the empty zone that ends the product.
  // By then, every pass is folded.
  enum class Told : std::uint8_t { kNo, kYes };
  Told ended = Told::kNo;
  // From when on the next rate of each render node on the product is measured,
  // by the number of the render node. It is the time of its first zone, and
  // then of its last film folded. A render node that got no zone has no entry.
  std::map<base::identity::RenderNodeId, std::chrono::steady_clock::time_point>
      since;
  // The phase that shows the line "Rendering <file>", and the progress that
  // counts into it. The run gives both as the frame starts.
  std::unique_ptr<base::diagnostic::ProgressPhase> phase;
  ProductProgress progress;

  // The fewest passes that a pixel of the product film holds; 0 before the
  // film starts, or while a pixel holds none.
  [[nodiscard]] base::quantity::PassCount FoldedPasses() const {
    return product_film != nullptr ? product_film->folded().In(zone)
                                   : base::quantity::PassCount();
  }

  // `passes` as passes of the whole image: its passes of image tiles over the
  // image tiles of the image. A pass of half the image is half a pass.
  // NOLINTNEXTLINE(custom-umbra-unit-return): rates divide its fraction.
  [[nodiscard]] double ImagePassesOf(
      const contract::film::ZonePasses& passes) const {
    const base::quantity::ImageTileCount tiles = zone.size();
    return tiles == base::quantity::ImageTileCount()
               ? 0.0
               : static_cast<double>(
                     contract::film::ImageTilePasses(passes).Value()) /
                     static_cast<double>(tiles.Value());
  }

  // Whether every pass that this run renders of the product is folded.
  [[nodiscard]] bool IsDone() const {
    return product_film != nullptr && FoldedPasses() >= wanted;
  }

  // Whether the product is finished once IsDone: no pass of it is left for
  // another run.
  [[nodiscard]] bool IsLast() const {
    return wanted >= base::quantity::PassesOf(product.samples_per_pixel);
  }
};

// `image_passes`, a sum of ImagePassesOf, rounded to whole passes, as the
// figures of a frame count them. A film may hold a part of a pass of the image,
// so only a sum of them is rounded: rounding each part first would count half
// a pass as a whole one.
inline base::quantity::PassTotal WholePassesOf(double image_passes) {
  return base::quantity::PassTotal(
      static_cast<std::uint64_t>(std::llround(image_passes)));
}

// The product frames of `products` in frame `frame`, in their order. Fails
// as ProductFrameOf does.
std::expected<std::vector<std::unique_ptr<ProductFrameState>>,
              base::core::Error>
ProductFramesOf(std::vector<contract::product::RenderProduct> products,
                base::quantity::FrameIndex frame);

// The frame at `time_code` as a checkpoint holds it, from its product frames.
checkpoint::CheckpointFrame CheckpointOf(
    std::optional<base::quantity::TimeCode> time_code,
    const std::vector<std::unique_ptr<ProductFrameState>>& product_frames);

// A refusal to resume, for `why`. Its code is kFailedPrecondition, which
// Coordinate gives for nothing else. Its message is "the checkpoint cannot
// be resumed: <why>".
base::core::Error NotResumable(std::string_view why);

// The passes that `frame`, of a checkpoint, holds of each of its products, as
// the log says them when a run resumes:
//
//   4 of the 6 passes of beauty.0002.exr,
//   1 of the 3 passes of second.0002.exr
//
// A product without a file name is named by its index in the render settings.
std::string HeldPasses(const checkpoint::CheckpointFrame& frame);

// Makes `product_frame` go on from `resumed`, a product of the checkpoint. It
// takes the camera's view from there too, and StartFilm the film. When the
// checkpoint holds no pass of the product, nothing changes.
//
// Fails as NotResumable, naming the product, when `resumed` is another product:
// its file, its samples per pixel, the size of its data window or its vars
// differ, or its numbers do not fill that window.
std::expected<void, base::core::Error> Resume(
    ProductFrameState& product_frame,
    std::shared_ptr<const checkpoint::CheckpointProduct> resumed);

// How many passes a run asks of a product of `samples_per_pixel`: all of them,
// or those before `to_pass` when it comes first.
[[nodiscard]] base::quantity::PassCount PassesAsked(
    base::quantity::SampleCount samples_per_pixel,
    std::optional<base::quantity::PassCount> to_pass);

// Decides which passes the run renders of `product_frame`, and makes the
// ledger that hands them out. Call it after Resume. The zones are those of a
// run on devices of `kind` (ProductFrameState::zones), over image tiles
// numbered in `order`. The run renders the passes that the checkpoint lacks,
// image tile by image tile. With
// `to_pass`, it renders none from that pass on, and none at all in an image
// tile that holds that many already. For example, a product has 1024 passes,
// and its checkpoint holds [0, 64) of each image tile:
//
//   to_pass    renders       holds in the end
//   none       [64, 1024)    1024 passes
//   256        [64, 256)     256 passes
//   32         nothing       64 passes
//
// A checkpoint of a run suspended mid-frame may hold [0, 1024) of its first
// image tiles, [0, 48) of the next, and nothing of the rest. Without
// `to_pass`, the run renders [48, 1024) of the second ones, and every pass of
// the others.
void HandOut(ProductFrameState& product_frame,
             std::optional<base::quantity::PassCount> to_pass,
             contract::metric::DeviceKind kind,
             contract::product::ImageTileOrder order);

// Starts the product film of `product_frame`: the one of its product among
// `product_films`, which nothing else reads. The film gets the image tiles
// of the product's window, in the order that HandOut set. It holds the
// passes of the checkpoint that the product goes on from, if any. Fails with
// kInternal when no product film was reserved for the product, or when the
// frame is larger than what was reserved.
std::expected<void, base::core::Error> StartFilm(
    ProductFrameState& product_frame,
    std::vector<contract::film::ProductFilm>& product_films);

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
