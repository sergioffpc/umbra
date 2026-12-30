// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node keeps the progress count up to date. What it counts
// is in include/umbra/coordinator/run/product_progress.h.
//
// Each event is about one render node: a heartbeat, a film folded, passes that
// a device lost, or a loss. So the sum over all of them is never computed
// again. The coordinator node takes the count before and after the event, for
// that render node alone, and moves the phase by the difference.
//
// The passes folded add with no limit of their own. They are those of films
// that the pass ledger checked (include/umbra/contract/pass/pass_ledger.h):
// each pass of the product folds once, so their sum is at most the product's
// passes.

#include "umbra/coordinator/run/product_progress.h"

#include <algorithm>
#include <cstdint>
#include <limits>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {
namespace {

// The sum of `one` and `other`, or the most that their count holds when the
// sum is more.
base::quantity::ImageTilePassTotal CappedSum(
    base::quantity::ImageTilePassTotal one,
    base::quantity::ImageTilePassTotal other) {
  constexpr base::quantity::ImageTilePassTotal kMost(
      std::numeric_limits<base::quantity::ImageTilePassTotal::Rep>::max());
  return other > kMost - one ? kMost : one + other;
}

}  // namespace

template <typename Change>
void ProductProgress::Update(base::identity::RenderNodeId render_node,
                             const Change& change) {
  Sender& sender = senders_[render_node];
  const std::uint64_t before =
      WholePasses(CappedSum(folded_, sender.Unsent())).Value();
  change(sender);
  const std::uint64_t after =
      WholePasses(CappedSum(folded_, sender.Unsent())).Value();
  if (phase_ == nullptr) {
    return;
  }
  if (after >= before) {
    phase_->Add(after - before);
  } else {
    phase_->Remove(before - after);
  }
}

void ProductProgress::Heard(base::identity::RenderNodeId render_node,
                            base::quantity::ImageTilePassTotal finished) {
  Update(render_node, [finished](Sender& sender) {
    // The count only grows. An older heartbeat that arrives late takes
    // nothing back.
    sender.finished = std::max(sender.finished, finished);
  });
}

void ProductProgress::Folded(base::identity::RenderNodeId render_node,
                             base::quantity::ImageTilePassTotal passes) {
  Update(render_node, [this, passes](Sender& sender) {
    sender.folded += passes;
    folded_ += passes;
  });
}

void ProductProgress::Dropped(base::identity::RenderNodeId render_node,
                              base::quantity::ImageTilePassTotal passes) {
  Update(render_node, [passes](Sender& sender) {
    sender.dropped = CappedSum(sender.dropped, passes);
  });
}

void ProductProgress::Lost(base::identity::RenderNodeId render_node) {
  Update(render_node,
         [](Sender& sender) { sender.state = Sender::State::kLost; });
}

void ProductProgress::Resumed(base::quantity::ImageTilePassTotal passes) {
  const std::uint64_t before = WholePasses(folded_).Value();
  folded_ += passes;
  if (phase_ != nullptr) {
    phase_->AddEarlier(WholePasses(folded_).Value() - before);
  }
}

base::quantity::PassTotal ProductProgress::WholePasses(
    base::quantity::ImageTilePassTotal passes) const {
  return base::quantity::PassTotal(
      passes.Value() / std::max<std::uint64_t>(image_tiles_.Value(), 1));
}

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
