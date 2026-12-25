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

#include "umbra/coordinator/run/product_progress.h"

#include <algorithm>
#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

template <typename Change>
void ProductProgress::Update(base::identity::RenderNodeId render_node,
                             const Change& change) {
  Sender& sender = senders_[render_node];
  // The sum is in 64 bits. A heartbeat may report any 32-bit count, and the
  // folded passes add to it.
  const std::uint64_t before =
      std::uint64_t{folded_.Value()} + sender.Unsent().Value();
  change(sender);
  const std::uint64_t after =
      std::uint64_t{folded_.Value()} + sender.Unsent().Value();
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
                            base::quantity::PassCount finished) {
  Update(render_node, [finished](Sender& sender) {
    // The count only grows. An older heartbeat that arrives late takes
    // nothing back.
    sender.finished = std::max(sender.finished, finished);
  });
}

void ProductProgress::Folded(base::identity::RenderNodeId render_node,
                             base::quantity::PassCount passes) {
  Update(render_node, [this, passes](Sender& sender) {
    sender.folded += passes;
    folded_ += passes;
  });
}

void ProductProgress::Dropped(base::identity::RenderNodeId render_node,
                              base::quantity::PassCount passes) {
  Update(render_node, [passes](Sender& sender) { sender.dropped += passes; });
}

void ProductProgress::Lost(base::identity::RenderNodeId render_node) {
  Update(render_node,
         [](Sender& sender) { sender.state = Sender::State::kLost; });
}

void ProductProgress::Resumed(base::quantity::PassCount passes) {
  folded_ += passes;
  if (phase_ != nullptr) {
    phase_->AddEarlier(passes.Value());
  }
}

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
