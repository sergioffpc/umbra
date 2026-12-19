// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// One product frame on the coordinator node. A product frame is one render
// product of one frame of the run. Its state holds:
// - the product, as its file is written;
// - its ledger of passes (include/umbra/contract/pass/pass_ledger.h);
// - the product film that its partial films fold into
//   (include/umbra/contract/film/product_film.h).
// The product film has the layout that a render node's devices give their
// device films (contract::film::PlanFilm). So a partial film folds plane by
// plane. frame_passes.h hands out the passes and folds the films. frame_write.h
// writes a product frame once it is folded whole.
//
// A checkpoint takes its frame from the product frames. Each product frame
// gives its current buffer and the passes folded into it, read between two
// folds. A run that resumes from a checkpoint starts each product frame of
// the checkpoint's frame in progress from that film and those passes. It
// does so only once it finds that the product is still the scene's. What a
// checkpoint holds is in include/umbra/coordinator/checkpoint/checkpoint.h.
// When the coordinator node writes one is in
// include/umbra/coordinator/run/coordinator_node.h.

#pragma once

#include <chrono>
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
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/product_film.h"
#include "umbra/contract/pass/pass_ledger.h"
#include "umbra/contract/product/buffer_layout.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/product_progress.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// The state of one product frame on the coordinator node: its ledger of
// passes, and the product film that its partial films fold into.
struct ProductFrameState {
  // The render product, as its file is written.
  contract::product::RenderProduct product;
  // The source and the channels of each render buffer of the product's
  // layout (contract::product::LayoutOf), in order. The product's render vars
  // come first, then the inputs of the denoise.
  std::vector<contract::product::BufferSlot> slots;
  // How the film lays out the planes of the slots a device renders, in
  // slot order.
  contract::film::FilmLayout layout;
  // Where each pass of the product is: not handed out yet, held by a
  // render node, returned, or folded. Made with the product.
  std::unique_ptr<contract::pass::PassLedger> ledger;
  // The product film, reserved for the run. Null until the write of the
  // frame before frees it and this frame starts on it.
  contract::film::ProductFilm* UMBRA_NULLABLE product_film = nullptr;
  // The product of the checkpoint that this product frame resumes from,
  // which holds some of its passes. Null for a product frame rendered from
  // nothing.
  const checkpoint::CheckpointProduct* UMBRA_NULLABLE resumed = nullptr;
  // What has been folded, with the product's file, frame and index.
  ProductFrameFigures figures;
  // The passes of the partial film that is arriving, from its header. Only
  // one film of a product arrives at a time (ProductFilm).
  contract::film::PassRanges arriving;
  // When the coordinator node granted the last film (kFilmSend), on its clock,
  // and how long the film's chunks have taken to fold so far. The film's
  // cost is measured from both once the film is whole
  // (include/umbra/coordinator/run/film_interval.h).
  std::chrono::steady_clock::time_point granted;
  std::chrono::duration<double> folding{0.0};
  // Whether every render node has been told that the product has no pass
  // left. Every pass is folded by then, and an empty block went to each
  // render node.
  enum class Told : std::uint8_t { kNo, kYes };
  Told ended = Told::kNo;
  // Where each render node's next rate on the product is measured from, by
  // the render node's id. It is the time of the render node's first block,
  // then of its last film folded whole. No entry exists before the first
  // block.
  std::map<base::identity::RenderNodeId, std::chrono::steady_clock::time_point>
      since;
  // The "Rendering <file>" phase, and the progress that counts into it,
  // from the frame's start.
  std::unique_ptr<base::diagnostic::ProgressPhase> phase;
  ProductProgress progress;

  // Whether every pass of the product is folded.
  [[nodiscard]] bool IsDone() const {
    return product_film != nullptr &&
           product_film->folded().passes() >=
               base::quantity::PassesOf(product.samples_per_pixel);
  }
};

// The product frames of `products` in frame `frame`, in their order. Fails
// as ProductFrameOf does.
std::expected<std::vector<std::unique_ptr<ProductFrameState>>,
              base::core::Error>
ProductFramesOf(std::vector<contract::product::RenderProduct> products,
                base::quantity::FrameIndex frame);

// The checkpoint's frame at `time_code`, whose product frames are
// `product_frames`. CheckpointProductOf takes each product.
checkpoint::CheckpointFrame CheckpointOf(
    std::optional<base::quantity::TimeCode> time_code,
    const std::vector<std::unique_ptr<ProductFrameState>>& product_frames);

// A refusal to resume, for `why`. Its code is kFailedPrecondition, which
// Coordinate gives for nothing else. Its message is "the checkpoint cannot
// be resumed: <why>".
base::core::Error NotResumable(std::string_view why);

// The passes that `frame`, a frame of a checkpoint, holds of each of its
// products, as the resume line says them:
//
//   4 of the 6 passes of beauty.0002.exr,
//   1 of the 3 passes of second.0002.exr
//
// A product whose file has no name yet is named by its index in the render
// settings.
std::string HeldPasses(const checkpoint::CheckpointFrame& frame);

// Has `product_frame` resume from `resumed`, a product of the checkpoint. The
// ledger then hands out only the passes the checkpoint lacks. The product film
// starts from the checkpoint's film (ResumedFilmOf). A product with no pass
// in the checkpoint renders from nothing. Fails as NotResumable, naming the
// product, when `resumed` is not this product. Then `resumed` has another
// file, samples per pixel, data window or vars, or no count per pixel.
std::expected<void, base::core::Error> Resume(
    ProductFrameState& product_frame,
    const checkpoint::CheckpointProduct& resumed);

// The film that `product_frame`, resumed, starts from: the checkpoint's counts
// in the count plane, and the means of each var in its own plane.
std::vector<float> ResumedFilmOf(const ProductFrameState& product_frame);

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
