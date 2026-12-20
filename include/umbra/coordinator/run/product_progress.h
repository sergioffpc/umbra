// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The progress of a product frame on the coordinator node: how many of its
// sample passes are rendered. The product frame's "Rendering <file>" line
// shows this count. This file owns how the coordinator node counts progress.
//
// A pass reaches the coordinator node in a partial film. Each render node sends
// at most one partial film every film interval T
// (include/umbra/network/service/render_node.h). T may be as long as 60 s
// (include/umbra/coordinator/run/film_interval.h). Progress counted from the
// films alone would stand still for T, then jump.
//
// So each render node also sends a heartbeat every second
// (include/umbra/network/protocol/protocol.h). The heartbeat says how many
// passes of each product frame the render node's devices have finished, sent or
// not. The progress adds what the folded films hold to what the render nodes
// finished beyond it:
//
//   progress = folded + Σᵣ max(0, finished(r) − folded(r))
//
// with
//
//   folded       the passes of every folded film, and of the checkpoint
//                the product frame resumes from;
//   folded(r)    the passes of the folded films of render node r;
//   finished(r)  the passes r has finished, from its last heartbeat.
//
// For example, say render node 1 has 40 passes folded and has finished 55.
// Render node 2 has 30 folded and has finished 30. The progress is
// 70 + 15 + 0 = 85 passes.
//
// The progress moves on every heartbeat, at most a heartbeat behind the
// devices. A pass counts once. Before its film folds, it counts in
// finished(r) − folded(r). After, it counts in folded, and no longer in the
// difference. A film may fold before the heartbeat that reports its passes.
// Then folded counts the film, and the difference stays at 0 until the
// heartbeats catch up.
//
// A lost render node takes its finished, unsent passes off the progress.
// Those passes return to be handed out again. They count again as another
// render node renders them. The passes of the lost render node's folded
// films stay counted.
//
// A device of a render node may fail, and lose the passes in its film
// (include/umbra/network/protocol/protocol.h). Those it finished leave the
// progress. They stay in the render node's finished count, which only
// grows. So dropped(r), the finished passes r lost, come off:
//
//   unsent(r) = max(0, finished(r) − folded(r) − dropped(r))
//
// The coordinator node sizes blocks by a rate it measures from the films only
// (include/umbra/coordinator/run/coordinator_node.h). A heartbeat says that a
// pass is finished, not that the pass reached the coordinator node.

#pragma once

#include <cstdint>
#include <map>

#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// The passes of one product frame rendered so far, as the file description
// counts them. The count goes into the product frame's phase, if there is
// one. A render node is named by its id in the run. The class is not
// thread-safe. Only the coordinator node's receiving thread calls it.
class ProductProgress {
 public:
  // A product frame with no pass rendered. The progress counts into
  // `phase`, if there is one, and `phase` outlives the progress.
  explicit ProductProgress(base::diagnostic::ProgressPhase* UMBRA_NULLABLE phase
                               UMBRA_LIFETIME_CAPTURE_BY_THIS = nullptr)
      : phase_(phase) {}

  // Records a heartbeat: `render_node` has finished `finished` passes of
  // the product frame so far. A heartbeat of a lost render node counts
  // nothing.
  void Heard(base::identity::RenderNodeId render_node,
             base::quantity::PassCount finished);

  // Records that a partial film of `passes` passes from `render_node` is
  // folded.
  void Folded(base::identity::RenderNodeId render_node,
              base::quantity::PassCount passes);

  // Records that a device of `render_node` failed, and lost `passes`
  // finished passes with its film. They no longer count. The render node's
  // heartbeats count them on.
  void Dropped(base::identity::RenderNodeId render_node,
               base::quantity::PassCount passes);

  // Records that `render_node` is lost. Its finished passes that no folded
  // film holds no longer count. Its later heartbeats count nothing.
  void Lost(base::identity::RenderNodeId render_node);

  // Records that the product frame resumes from a checkpoint whose film
  // holds `passes` passes. They count as folded, and belong to no render
  // node.
  void Resumed(base::quantity::PassCount passes);

 private:
  // What one render node has finished and has had folded.
  struct Sender {
    // The passes the render node has finished, from its latest heartbeat.
    base::quantity::PassCount finished;
    // The passes of the render node's folded films.
    base::quantity::PassCount folded;
    // The finished passes that the render node's failed devices lost.
    base::quantity::PassCount dropped;
    // Whether the render node is lost. A lost render node counts no unsent
    // pass.
    enum class State : std::uint8_t { kRendering, kLost };
    State state = State::kRendering;

    // The render node's finished passes that no folded film holds.
    [[nodiscard]] base::quantity::PassCount Unsent() const {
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

  // The phase the progress counts into, or null for none.
  base::diagnostic::ProgressPhase* UMBRA_NULLABLE phase_;
  // Each render node's sender, by the render node's id.
  std::map<base::identity::RenderNodeId, Sender> senders_;
  // The passes of every folded film, and of the checkpoint resumed from.
  base::quantity::PassCount folded_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
