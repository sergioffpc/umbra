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
  // render node, returned, or folded. Made with the product.
  std::unique_ptr<contract::pass::PassLedger> ledger;
  // The product film, whose memory serves the whole run. Null while the write
  // of the frame before still reads from it.
  contract::film::ProductFilm* UMBRA_NULLABLE product_film = nullptr;
  // The product of the checkpoint that this product frame goes on from. Null
  // when it starts with no pass.
  const checkpoint::CheckpointProduct* UMBRA_NULLABLE resumed = nullptr;
  // What has been folded, with the product's file, frame and index.
  ProductFrameFigures figures;
  // The passes of the partial film that is arriving, from its header. Only
  // one film of a product arrives at a time (ProductFilm).
  contract::film::PassRanges arriving;
  // When the coordinator node let the last film come (kFilmSend), on its clock,
  // and how long the chunks of that film have taken to fold so far. The cost of
  // the film comes from both (include/umbra/coordinator/run/film_interval.h).
  std::chrono::steady_clock::time_point granted;
  std::chrono::duration<double> folding{0.0};
  // Whether every render node was sent the empty block that ends the product.
  // By then, every pass is folded.
  enum class Told : std::uint8_t { kNo, kYes };
  Told ended = Told::kNo;
  // From when on the next rate of each render node on the product is measured,
  // by the number of the render node. It is the time of its first block, and
  // then of its last film folded. A render node that got no block has no entry.
  std::map<base::identity::RenderNodeId, std::chrono::steady_clock::time_point>
      since;
  // The phase that shows the line "Rendering <file>", and the progress that
  // counts into it. The run gives both as the frame starts.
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

// Makes `product_frame` go on from `resumed`, a product of the checkpoint. The
// ledger then hands out only the passes that the checkpoint lacks, and
// ResumedFilmOf gives the film to start from. When the checkpoint holds no pass
// of the product, nothing changes.
//
// Fails as NotResumable, naming the product, when `resumed` is another product:
// its file, its samples per pixel, the size of its data window or its vars
// differ, or its numbers do not fill that window.
std::expected<void, base::core::Error> Resume(
    ProductFrameState& product_frame,
    const checkpoint::CheckpointProduct& resumed);

// The film that `product_frame` starts from when it is resumed: the
// checkpoint's counts and means, each in its plane.
std::vector<float> ResumedFilmOf(const ProductFrameState& product_frame);

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
