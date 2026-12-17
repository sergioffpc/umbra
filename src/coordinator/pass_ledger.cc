// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the pass ledger of a product frame moves its passes. Where each pass
// is, and why, is in include/umbra/coordinator/pass_ledger.h.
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

#include "umbra/coordinator/pass_ledger.h"

#include <algorithm>
#include <cstdint>
#include <span>
#include <utility>

#include "umbra/core/safety.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/pass_ranges.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

namespace {

// Adds to `left` the passes of `range` that no range of `off` holds. The
// ranges of `off` are sorted and disjoint.
void AddUncovered(device::PassBatch range,
                  std::span<const device::PassBatch> off,
                  device::PassRanges& left) {
  std::uint32_t first = range.first;
  for (const device::PassBatch& cut : off) {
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

device::PassRanges Without(const device::PassRanges& from,
                           const device::PassRanges& taken) {
  device::PassRanges left;
  for (const device::PassBatch& range : from.ranges()) {
    AddUncovered(range, taken.ranges(), left);
  }
  return left;
}

device::PassBatch PassLedger::Take(std::uint32_t render_node,
                                   std::uint32_t size) {
  device::PassBatch block{.first = 0, .end = 0};
  if (!returned_.ranges().empty()) {
    const device::PassBatch range = returned_.ranges().front();
    block = {
        .first = range.first,
        .end = range.first + std::min(std::max(size, 1U), range.size()),
    };
    returned_ = Without(returned_, device::PassRanges{block});
  } else {
    block = counter_.Take(std::max(size, 1U));
  }
  if (!block.IsEmpty()) {
    device::PassRanges& held = held_[render_node];
    const std::uint32_t before = held.passes();
    held.Add(block);
    UMBRA_ASSERT(held.passes() == before + block.size(),
                 "a pass is in one place at a time: the counter and the "
                 "returned ranges hold no pass a render node holds, so the "
                 "block adds all its passes");
  }
  return block;
}

void PassLedger::Folded(std::uint32_t render_node,
                        const device::PassRanges& ranges) {
  const auto found = held_.find(render_node);
  if (found == held_.end()) {
    return;
  }
  found->second = Without(found->second, ranges);
  if (found->second.passes() == 0) {
    held_.erase(found);
  }
}

device::PassRanges PassLedger::Return(std::uint32_t render_node) {
  const auto found = held_.find(render_node);
  if (found == held_.end()) {
    return {};
  }
  device::PassRanges returned = std::move(found->second);
  held_.erase(found);
  const std::uint32_t before = returned_.passes();
  returned_.Add(returned);
  UMBRA_ASSERT(returned_.passes() == before + returned.passes(),
               "a pass is in one place at a time: a returned pass is held "
               "by no render node until it is handed out again, so those "
               "the render node held add to the returned ones");
  return returned;
}

std::uint32_t PassLedger::PassesLeft() const {
  return returned_.passes() + (counter_.count() - counter_.taken());
}

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END
