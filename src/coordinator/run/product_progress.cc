// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node counts a product frame's progress from heartbeats
// and films. The reasons are in
// include/umbra/coordinator/run/product_progress.h.
//
// 1. A change reaches one render node: a heartbeat, a folded film, or a loss.
// 2. The coordinator node recomputes that render node's unsent passes.
// 3. The coordinator node moves the phase by the difference in progress.

#include "umbra/coordinator/run/product_progress.h"

#include <algorithm>
#include <cstdint>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

template <typename Change>
void ProductProgress::Update(std::uint32_t render_node, const Change& change) {
  Sender& sender = senders_[render_node];
  // The sum is in 64 bits. A heartbeat may report any 32-bit count, and the
  // folded passes add to it.
  const std::uint64_t before = std::uint64_t{folded_} + sender.Unsent();
  change(sender);
  const std::uint64_t after = std::uint64_t{folded_} + sender.Unsent();
  if (phase_ == nullptr) {
    return;
  }
  if (after >= before) {
    phase_->Add(after - before);
  } else {
    phase_->Remove(before - after);
  }
}

void ProductProgress::Heard(std::uint32_t render_node, std::uint32_t finished) {
  Update(render_node, [finished](Sender& sender) {
    // The count only grows. An older heartbeat that arrives late takes
    // nothing back.
    sender.finished = std::max(sender.finished, finished);
  });
}

void ProductProgress::Folded(std::uint32_t render_node, std::uint32_t passes) {
  Update(render_node, [this, passes](Sender& sender) {
    sender.folded += passes;
    folded_ += passes;
  });
}

void ProductProgress::Lost(std::uint32_t render_node) {
  Update(render_node,
         [](Sender& sender) { sender.state = Sender::State::kLost; });
}

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
