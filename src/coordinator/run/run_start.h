// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a run has to do of each of its frames. A run directory may hold a part
// of the run already, and then its files say how far each frame got
// (include/umbra/coordinator/directory/run_directory.h). A run also may stop
// each frame at an earlier pass (RunRequest::to_pass). Both decide the work
// that is left.
//
// For example, a run of 4 frames of 1024 passes goes on with --to-pass=64:
//
//   frame   on the disk                            work
//   1       its image, no checkpoint               none: it is finished
//   2       checkpoint of 64 passes, its image     none: it is far enough
//   3       checkpoint of 64 passes, no image      write its image
//   4       checkpoint of 30 passes                render passes 30 to 63
//
// Only the headers of the checkpoints are read here. The films of a checkpoint
// may take gigabytes, so they are read when their frame's turn comes.

#pragma once

#include <cstdint>
#include <expected>
#include <set>
#include <string>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/checkpoint/checkpoint_file.h"
#include "umbra/coordinator/run/coordinator_node.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// What the run has to do of a frame.
enum class FrameWork : std::uint8_t {
  // Render it: from its checkpoint, or else from its first pass.
  kRender,
  // Write its images from its checkpoint, which holds every pass that this run
  // asks for.
  kWrite,
  // Nothing. It is unfinished, but its checkpoint and its images already hold
  // every pass that this run asks for.
  kHeld,
  // Nothing. It is finished.
  kFinished,
};

// What a run finds of one frame.
struct FrameStart {
  // What is left to do.
  FrameWork work = FrameWork::kRender;
  // The file of its checkpoint. Empty when it has none.
  std::string checkpoint;
};

// Where a run starts.
struct RunStartAt {
  // What it finds of each frame, by the frame's index.
  std::vector<FrameStart> frames;

  // The checkpoints that the run found.
  [[nodiscard]] std::set<std::string> Checkpoints() const;
};

// The products of each frame of a run, by the frame's index.
using ProductsByFrame =
    std::vector<std::vector<contract::product::RenderProduct>>;

// Where the run of `request`, whose frames have `products`, starts. A new run
// renders every frame. A resumed one looks in its run directory, and `identity`
// says which run this is. Logs where a resumed run goes on. Fails as
// NotResumable when a checkpoint cannot be read, is of another run, or is of a
// frame that this run does not render.
[[nodiscard]] std::expected<RunStartAt, base::core::Error> StartOf(
    const RunRequest& request, const ProductsByFrame& products,
    const checkpoint::CheckpointIdentity& identity);

// Logs how much of the disk the checkpoints of the frames may take that the run
// of `request` renders from `start` and leaves unfinished. Logs nothing when it
// leaves none.
void LogCheckpointSpace(const RunRequest& request,
                        const ProductsByFrame& products,
                        const RunStartAt& start);

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
