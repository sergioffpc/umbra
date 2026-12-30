// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The progress count: how many passes of a product frame are rendered so far.
// The line "Rendering <file>" shows it. This file owns how the coordinator node
// counts it.
//
// A pass is one sample of every pixel
// (include/umbra/contract/pass/image_tile_counter.h). Passes reach the
// coordinator node in partial films, which it folds into the image
// (include/umbra/coordinator/run/coordinator_node.h).
//
// The problem. A render node sends a partial film only once per film interval,
// which may be as long as 60 s (include/umbra/coordinator/run/film_interval.h).
// A count of the passes folded would stand still for a minute, and then jump.
//
// The solution. Each render node also sends a heartbeat every second
// (include/umbra/network/protocol/liveness.h). It says how many passes of the
// product the render node has finished since it started on it, sent or not. So
// the coordinator node counts two things: the passes folded, and those that a
// render node has finished and that are in no film folded. For example:
//
//                   finished   folded   not in a film
//   render node 1      55        40          15
//   render node 2      30        30           0
//   sum                          70          15        progress: 85
//
// When a film of 15 passes of render node 1 folds, they move from the last
// column to the one before. The progress stays 85, so no pass counts twice. A
// film may also fold before the heartbeat that counts its passes. The render
// node then has more passes folded than finished. The last column is 0 until
// the heartbeats catch up.
//
// Passes that are lost leave the progress, and count again when another render
// node renders them:
//
// - A render node is lost. What it had finished and not sent is gone. Its films
//   already folded still count.
// - A GPU of a render node fails, and the passes of its film are gone
//   (kPassesLost, include/umbra/network/protocol/protocol.h). The heartbeats go
//   on counting them, since the finished count only grows. So they are taken
//   off as dropped.
//
// In a formula, over the render nodes r that are not lost:
//
//   progress = folded + Σᵣ max(0, finished(r) − folded(r) − dropped(r))
//
// Here `folded` alone is every pass folded, those of lost render nodes
// included. A product frame that goes on from a checkpoint starts with the
// passes of the checkpoint in it.
//
// The counts are of passes of image tiles: a pass of a zone of 64 image tiles
// counts 64 (include/umbra/contract/film/zone_passes.h). The line shows the
// whole passes of the image they make: the count over the image's image tiles,
// rounded down.
//
// The progress is for the user alone. The sizes of the zones come from the
// films. A heartbeat says that a pass is finished, and not that it arrived.
//
// A heartbeat and a kPassesLost are messages, and their counts may be any
// number. The product's two sums that take one, the passes of a render node
// not yet folded and its passes dropped, stop at the most that their count
// holds (base::quantity::ImageTilePassTotal). A render node that says a wrong
// number shows a wrong progress, and changes nothing else.

#pragma once

#include <cstdint>
#include <map>

#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// The progress count of one product frame. It counts into the phase of the
// product frame, which shows the line, if there is one. A render node is named
// by its number in the run. The class is not thread-safe. Only the coordinator
// node's receiving thread calls it.
class ProductProgress {
 public:
  // A product frame of an image of `image_tiles`, with no pass rendered.
  // The progress counts into `phase`, if there is one, and `phase` outlives
  // the progress.
  explicit ProductProgress(base::quantity::ImageTileCount image_tiles =
                               base::quantity::ImageTileCount(1),
                           base::diagnostic::ProgressPhase* UMBRA_NULLABLE phase
                               UMBRA_LIFETIME_CAPTURE_BY_THIS = nullptr)
      : image_tiles_(image_tiles), phase_(phase) {}

  // Records a heartbeat: `render_node` has finished `finished` passes of
  // image tiles of the product frame so far. A heartbeat of a lost render
  // node counts nothing.
  void Heard(base::identity::RenderNodeId render_node,
             base::quantity::ImageTilePassTotal finished);

  // Records that a partial film of `passes` passes of image tiles from
  // `render_node` is folded.
  void Folded(base::identity::RenderNodeId render_node,
              base::quantity::ImageTilePassTotal passes);

  // Records that a device of `render_node` failed, and that `passes` finished
  // passes of image tiles are gone with its film. They no longer count,
  // though the render node's heartbeats still count them.
  void Dropped(base::identity::RenderNodeId render_node,
               base::quantity::ImageTilePassTotal passes);

  // Records that `render_node` is lost. Its finished passes that are in no film
  // folded no longer count, and neither do its later heartbeats.
  void Lost(base::identity::RenderNodeId render_node);

  // Records that the product frame resumes from a checkpoint whose film holds
  // `passes` passes of image tiles. They count as folded, by no render node.
  // The phase counts them as an earlier run's work, so its rate leaves them
  // out. Call it before the phase shows its line.
  void Resumed(base::quantity::ImageTilePassTotal passes);

 private:
  // What one render node has finished and has had folded.
  struct Sender {
    // The passes the render node has finished, from its latest heartbeat.
    base::quantity::ImageTilePassTotal finished;
    // The passes of the render node's folded films.
    base::quantity::ImageTilePassTotal folded;
    // The finished passes that the render node's failed devices lost.
    base::quantity::ImageTilePassTotal dropped;
    // Whether the render node is lost. A lost render node counts no unsent
    // pass.
    enum class State : std::uint8_t { kRendering, kLost };
    State state = State::kRendering;

    // The render node's finished passes that no folded film holds.
    [[nodiscard]] base::quantity::ImageTilePassTotal Unsent() const {
      if (state == State::kLost || finished <= folded ||
          finished - folded <= dropped) {
        return {};
      }
      return finished - folded - dropped;
    }
  };

  // Applies `change` to the sender of `render_node`. Then moves the phase by
  // the change in progress.
  template <typename Change>
  void Update(base::identity::RenderNodeId render_node, const Change& change);

  // The whole passes of the image that `passes` passes of image tiles make.
  [[nodiscard]] base::quantity::PassTotal WholePasses(
      base::quantity::ImageTilePassTotal passes) const;

  // The image tiles of the image, at least 1.
  base::quantity::ImageTileCount image_tiles_;
  // The phase the progress counts into, or null for none.
  base::diagnostic::ProgressPhase* UMBRA_NULLABLE phase_;
  // Each render node's sender, by the render node's id.
  std::map<base::identity::RenderNodeId, Sender> senders_;
  // The passes of every folded film, and of the checkpoint resumed from.
  base::quantity::ImageTilePassTotal folded_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
