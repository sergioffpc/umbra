// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The progress of a product frame on the coordinator of a distributed
// render: how many of its passes are rendered, as its "Rendering <file>"
// line shows them. This file owns how a distributed render counts its
// progress.
//
// A pass reaches the coordinator in a partial film, at most one every T
// per render node (include/umbra/remote/render_node.h): 30 s apart on a
// network. Counted from the films alone, the progress would stand still
// for T, then jump. So each render node also says, in its heartbeat, every
// second, how many passes of each product frame its devices have finished
// so far, sent or not (include/umbra/remote/protocol.h), and the progress
// counts
//
//   folded + Σ over render nodes r of max(0, finished(r) − folded(r))
//
// where folded is every pass of the films folded, and folded(r) those of
// r's films: what r finished that no folded film holds yet. It moves on
// every heartbeat, at most a heartbeat behind the devices. A pass counts
// once: before its film folds, in finished(r) − folded(r); after, in
// folded, and no more in the difference. A film that folds before the
// heartbeat that reports its passes is counted by folded, and the
// difference stays at 0 until the heartbeats catch up.
//
// A render node that is lost takes its finished, unsent passes off the
// progress: they return to be handed out again, and count again as they
// render again, on whichever render node renders them. The passes of its
// films folded stay counted. The rate a block is sized by is measured from
// the films only (include/umbra/coordinator/coordinator.h): a heartbeat
// says a pass is finished, not that it reached the coordinator.

#ifndef UMBRA_COORDINATOR_PRODUCT_PROGRESS_H_
#define UMBRA_COORDINATOR_PRODUCT_PROGRESS_H_

#include <cstdint>
#include <map>

#include "umbra/core/progress.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// The passes of one product frame rendered so far, as above, counted into
// its phase, if any. A render node is named by its number in the run. Not
// thread-safe: the coordinator's thread that receives calls it.
class ProductProgress {
 public:
  // A product frame with no pass rendered, which counts into `phase`, if
  // any, which outlives it.
  explicit ProductProgress(core::ProgressPhase* UMBRA_NULLABLE phase
                               UMBRA_LIFETIME_CAPTURE_BY_THIS = nullptr)
      : phase_(phase) {}

  // Render node `render_node` has finished `finished` passes of the product
  // frame so far, as its heartbeat says; nothing once it is lost.
  void Heard(std::uint32_t render_node, std::uint64_t finished);

  // A film of `passes` passes from `render_node` has folded.
  void Folded(std::uint32_t render_node, std::uint64_t passes);

  // `render_node` is lost: its finished passes no folded film holds count
  // no more, and neither do its later heartbeats.
  void Lost(std::uint32_t render_node);

  // The passes rendered, as above.
  [[nodiscard]] std::uint64_t passes() const { return passes_; }

 private:
  // What one render node finished and had folded.
  struct Sender {
    std::uint64_t finished = 0;
    std::uint64_t folded = 0;
    // Whether it is lost, after which it counts no unsent pass.
    enum class State : std::uint8_t { kRendering, kLost };
    State state = State::kRendering;

    // Its finished passes that no folded film holds.
    [[nodiscard]] std::uint64_t Unsent() const {
      return state == State::kLost || finished <= folded ? 0
                                                         : finished - folded;
    }
  };

  // Applies `change` to the sender of `render_node`, and moves passes(), and
  // the phase, by what that changed.
  template <typename Change>
  void Update(std::uint32_t render_node, const Change& change);

  core::ProgressPhase* UMBRA_NULLABLE phase_;
  // By render node number.
  std::map<std::uint32_t, Sender> senders_;
  // The passes of every film folded.
  std::uint64_t folded_ = 0;
  // See passes().
  std::uint64_t passes_ = 0;
};

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_COORDINATOR_PRODUCT_PROGRESS_H_
