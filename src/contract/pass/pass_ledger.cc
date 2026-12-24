// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the pass ledger moves passes from place to place.
// include/umbra/contract/pass/pass_ledger.h says what the places are.
//
// 1. Handing out a block. The block comes from the first range of returned
//    passes, cut to the block's size. With none returned, it comes from the
//    counter, which cuts it as it cuts a device's batch.
// 2. Moving the passes:
//    a. A block handed out is added to what its render node holds.
//    b. The passes of a folded film are taken off what their render node holds.
//    c. All that a lost render node holds goes to the returned passes.
//    d. When a render node loses only some passes, those of them that it holds
//       go to the returned passes.
// 3. Checking a film (IsHolding). Does the render node hold every pass that the
//    film names? Both are sorted lists of ranges. Two ranges that the render
//    node holds never touch, or they would be one. So each range of the film
//    has to lie inside a single range held. One walk along both lists checks
//    them all, and its cost is the two lengths added up.
// 4. Checking the ledger itself. A pass is in one place at a time. So a block
//    adds all its passes to those its render node holds, and the passes that a
//    render node gives back all add to the returned ones. The code asserts
//    both. A pass that was in two places would be rendered twice, and its
//    samples would count twice in the image.

#include "umbra/contract/pass/pass_ledger.h"

#include <algorithm>
#include <span>
#include <utility>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

film::PassBatch PassLedger::Take(base::identity::RenderNodeId render_node,
                                 base::quantity::PassCount size) {
  // A block holds at least one pass.
  const base::quantity::PassCount asked =
      std::max(size, base::quantity::PassCount(1));
  film::PassBatch block{};
  if (!returned_.ranges().empty()) {
    const film::PassBatch range = returned_.ranges().front();
    block = {
        .first = range.first,
        .end = range.first + std::min(asked, range.size()),
    };
    returned_ = film::Without(returned_, film::PassRanges{block});
  } else {
    block = counter_.Take(asked);
  }
  if (!block.IsEmpty()) {
    film::PassRanges& held = held_[render_node];
    const base::quantity::PassCount before = held.passes();
    held.Add(block);
    UMBRA_ASSERT(held.passes() == before + block.size(),
                 "a pass is in one place at a time: the counter and the "
                 "returned ranges hold no pass a render node holds, so the "
                 "block adds all its passes");
  }
  return block;
}

void PassLedger::Folded(base::identity::RenderNodeId render_node,
                        const film::PassRanges& ranges) {
  const auto found = held_.find(render_node);
  if (found == held_.end()) {
    return;
  }
  found->second = film::Without(found->second, ranges);
  if (found->second.passes() == base::quantity::PassCount()) {
    held_.erase(found);
  }
}

film::PassRanges PassLedger::Return(base::identity::RenderNodeId render_node) {
  const auto found = held_.find(render_node);
  if (found == held_.end()) {
    return {};
  }
  film::PassRanges returned = std::move(found->second);
  held_.erase(found);
  const base::quantity::PassCount before = returned_.passes();
  returned_.Add(returned);
  UMBRA_ASSERT(returned_.passes() == before + returned.passes(),
               "a pass is in one place at a time: a returned pass is held "
               "by no render node until it is handed out again, so those "
               "the render node held add to the returned ones");
  return returned;
}

film::PassRanges PassLedger::Return(base::identity::RenderNodeId render_node,
                                    const film::PassRanges& lost) {
  const auto found = held_.find(render_node);
  if (found == held_.end()) {
    return {};
  }
  // The passes of `lost` that the render node holds.
  film::PassRanges returned =
      film::Without(lost, film::Without(lost, found->second));
  found->second = film::Without(found->second, returned);
  if (found->second.passes() == base::quantity::PassCount()) {
    held_.erase(found);
  }
  const base::quantity::PassCount before = returned_.passes();
  returned_.Add(returned);
  UMBRA_ASSERT(returned_.passes() == before + returned.passes(),
               "a pass is in one place at a time: the passes returned were "
               "held by the render node, so none of them is returned yet");
  return returned;
}

bool PassLedger::IsHolding(base::identity::RenderNodeId render_node,
                           const film::PassRanges& ranges) const {
  const auto found = held_.find(render_node);
  const std::span<const film::PassBatch> held =
      found == held_.end() ? std::span<const film::PassBatch>()
                           : found->second.ranges();
  auto holder = held.begin();
  for (const film::PassBatch& range : ranges.ranges()) {
    // Skips the held ranges that end before this range starts.
    while (holder != held.end() && holder->end <= range.first) {
      ++holder;
    }
    if (holder == held.end() || range.first < holder->first ||
        holder->end < range.end) {
      return false;
    }
  }
  return true;
}

base::quantity::PassCount PassLedger::PassesLeft() const {
  return returned_.passes() + (counter_.count() - counter_.taken());
}

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
