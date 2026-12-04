// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator counts a product frame's progress from heartbeats and
// films; the reasons are in include/umbra/coordinator/product_progress.h.
// Each change recomputes the one render node's unsent passes and moves the
// total, and the phase, by the difference.

#include "umbra/coordinator/product_progress.h"

#include <algorithm>
#include <cstdint>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

template <typename Change>
void ProductProgress::Update(std::uint32_t render_node, const Change& change) {
  Sender& sender = senders_[render_node];
  const std::uint64_t before = folded_ + sender.Unsent();
  change(sender);
  const std::uint64_t after = folded_ + sender.Unsent();
  if (after >= before) {
    passes_ += after - before;
    if (phase_ != nullptr) {
      phase_->Add(after - before);
    }
  } else {
    passes_ -= before - after;
    if (phase_ != nullptr) {
      phase_->Remove(before - after);
    }
  }
}

void ProductProgress::Heard(std::uint32_t render_node, std::uint64_t finished) {
  Update(render_node, [finished](Sender& sender) {
    // Cumulative: an older heartbeat, overtaken, takes nothing back.
    sender.finished = std::max(sender.finished, finished);
  });
}

void ProductProgress::Folded(std::uint32_t render_node, std::uint64_t passes) {
  Update(render_node, [this, passes](Sender& sender) {
    sender.folded += passes;
    folded_ += passes;
  });
}

void ProductProgress::Lost(std::uint32_t render_node) {
  Update(render_node,
         [](Sender& sender) { sender.state = Sender::State::kLost; });
}

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END
