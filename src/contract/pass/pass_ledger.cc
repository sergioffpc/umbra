// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the pass ledger of a product frame moves its passes. Where each pass
// is, and why, is in include/umbra/contract/pass/pass_ledger.h.
//
// 1. A block comes from the first returned range, cut to the block's size.
//    With no returned range, the block comes from the counter. The counter
//    cuts it as it cuts a device's batch.
// 2. The ledger moves the passes:
//    a. the render node that receives a block adds it to what it holds;
//    b. a folded film takes its ranges off what its render node holds;
//    c. a render node that is gone moves all it holds to the returned
//       ranges.
// 3. Taking ranges off a list cuts each range by the ranges that overlap it.
//    Both lists are sorted and disjoint.
// 4. A pass is in one place at a time. So a block handed out adds all its
//    passes to what the render node holds. The passes a render node returns
//    all add to the returned ranges too. The code asserts both, since a pass
//    counted twice would weigh its samples twice.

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

namespace {

// Adds to `left` the passes of `range` that no range of `off` holds. The
// ranges of `off` are sorted and disjoint.
void AddUncovered(film::PassBatch range, std::span<const film::PassBatch> off,
                  film::PassRanges& left) {
  base::quantity::PassIndex first = range.first;
  for (const film::PassBatch& cut : off) {
    if (cut.first >= range.end) {
      break;
    }
    if (cut.end <= first) {
      continue;
    }
    if (cut.first > first) {
      left.Add({.first = first, .end = cut.first});
    }
    first = std::max(first, cut.end);
  }
  if (first < range.end) {
    left.Add({.first = first, .end = range.end});
  }
}

}  // namespace

film::PassRanges Without(const film::PassRanges& from,
                         const film::PassRanges& taken) {
  film::PassRanges left;
  for (const film::PassBatch& range : from.ranges()) {
    AddUncovered(range, taken.ranges(), left);
  }
  return left;
}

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
    returned_ = Without(returned_, film::PassRanges{block});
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
  found->second = Without(found->second, ranges);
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

base::quantity::PassCount PassLedger::PassesLeft() const {
  return returned_.passes() + (counter_.count() - counter_.taken());
}

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
