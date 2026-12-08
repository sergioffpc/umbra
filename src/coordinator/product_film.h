// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// One product frame on the coordinator: the product as it is written, its
// ledger of passes (include/umbra/coordinator/pass_ledger.h), and the two
// films its partial films fold into (include/umbra/coordinator/film_fold.h),
// laid out as a render node's device lays out its film (device::PlanFilm),
// so that a partial film folds plane by plane. How a run hands out its
// passes and folds its films is frame_run.h's; how it writes a product
// frame folded whole, frame_write.h's.
//
// A frame of the run's checkpoint is taken from its product frames: each
// one's current film, with the passes folded into it, read between two
// folds. A run resumed from a checkpoint has each product frame of the
// checkpoint's frame in progress start from that film and its passes, once
// the product is found to be still the scene's. What a checkpoint holds is
// include/umbra/render/checkpoint.h's, and when the coordinator takes one
// include/umbra/coordinator/coordinator.h's.

#ifndef UMBRA_COORDINATOR_PRODUCT_FILM_H_
#define UMBRA_COORDINATOR_PRODUCT_FILM_H_

#include <chrono>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/coordinator/coordinator.h"
#include "umbra/coordinator/film_fold.h"
#include "umbra/coordinator/pass_ledger.h"
#include "umbra/coordinator/product_progress.h"
#include "umbra/core/error.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/device/film.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/render/buffer_layout.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// One product frame on the coordinator: its ledger of passes, and its
// films, into which the partial films fold.
struct ProductFilm {
  // The product, as written.
  render::RenderProduct product;
  // The sources and channels of the render buffers of its layout
  // (render::LayoutOf), in order: its vars' first, then the denoise's
  // inputs.
  std::vector<render::BufferSlot> slots;
  // How its film lays out the planes of the slots a device renders, in
  // their order.
  device::FilmLayout layout;
  // Where each of its passes is: not yet handed out, held by a render
  // node, returned, or folded; made with the product.
  std::unique_ptr<PassLedger> ledger;
  // Its two films, reserved for the run; null until the frame starts.
  FilmFold* UMBRA_NULLABLE fold = nullptr;
  // The checkpoint's product it resumes from, which holds some of its
  // passes; null for a product frame rendered from nothing.
  const render::CheckpointProduct* UMBRA_NULLABLE resumed = nullptr;
  // What has been folded, its file, frame and product.
  ProductFrameFigures figures;
  // The passes of the partial film arriving, from its header: one at a
  // time per product (FilmFold).
  device::PassRanges arriving;
  // When the film granted last was let go (kFilmSend), on the
  // coordinator's clock, and the time its chunks took to fold so far:
  // what its cost is measured from once it is whole
  // (include/umbra/coordinator/film_interval.h).
  std::chrono::steady_clock::time_point granted;
  std::chrono::duration<double> folding{0.0};
  // Whether every render node has been told that it has no pass left,
  // every pass of it folded: an empty block of it went to each.
  enum class Told : std::uint8_t { kNo, kYes };
  Told ended = Told::kNo;
  // Where each render node's next rate on the product is measured from,
  // by its number: when its first block was handed, then when its last
  // film arrived whole; none before its first block.
  std::map<std::uint32_t, std::chrono::steady_clock::time_point> since;
  // Its "Rendering <file>" phase, and the progress that counts into it,
  // from the frame's start.
  std::unique_ptr<core::ProgressPhase> phase;
  ProductProgress progress;

  // Whether every pass of the product is folded.
  [[nodiscard]] bool IsDone() const {
    return fold != nullptr &&
           fold->folded().passes() >= product.samples_per_pixel;
  }
};

// The films of `products`, those of frame `frame`, in their order; fails as
// FilmOf does.
std::expected<std::vector<std::unique_ptr<ProductFilm>>, core::Error> FilmsOf(
    std::vector<render::RenderProduct> products, std::uint32_t frame);

// The checkpoint of the frame at `time_code`, whose product frames are
// `films`, as CheckpointProductOf takes each.
render::CheckpointFrame CheckpointOf(
    std::optional<double> time_code,
    const std::vector<std::unique_ptr<ProductFilm>>& films);

// A refusal to resume, for `why`: kFailedPrecondition, which Coordinate
// gives for nothing else, "the checkpoint cannot be resumed: <why>".
core::Error NotResumable(std::string_view why);

// The passes `frame`, a frame of a checkpoint, holds of each of its
// products, as the resume line says them: "4 of the 6 passes of
// beauty.0002.exr, 1 of the 3 passes of second.0002.exr"; a product whose
// file is not named yet is named by its index in the render settings.
std::string HeldPasses(const render::CheckpointFrame& frame);

// Has `film` resume from `resumed`, a product of the checkpoint: its ledger
// hands out only the passes the checkpoint lacks, and its films start from
// the checkpoint's (ResumedFilmOf). A product of no pass in the checkpoint
// renders from nothing. Fails with kInvalidArgument, naming the product,
// when `resumed` is not its product, as NotResumable: another file, samples
// per pixel or data window, or other vars, or no count per pixel.
std::expected<void, core::Error> Resume(
    ProductFilm& film, const render::CheckpointProduct& resumed);

// The film `film`, resumed, starts from: the checkpoint's counts in the
// count plane, and the means of its vars, each in its plane.
std::vector<float> ResumedFilmOf(const ProductFilm& film);

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_COORDINATOR_PRODUCT_FILM_H_
