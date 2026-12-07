// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a product frame's ledger moves its passes; where each pass is, and
// why, is in include/umbra/coordinator/pass_ledger.h.
//
// 1. A block takes from the first range returned, cut to its size, else
//    from the counter, which cuts it there as a device's batch is cut.
// 2. The render node it goes to adds it to what it holds; a film that
//    folds takes its ranges off that, and a render node gone moves all it
//    holds to the returned ranges.
// 3. Taking ranges off others cuts each range by those of the others that
//    overlap it, both lists sorted and disjoint.
// 4. Since a pass is in one place at a time, a block handed out and the
//    passes a render node returns each add all their passes where they
//    go: asserted, as a pass counted twice would weigh its samples twice.

#include "umbra/coordinator/pass_ledger.h"

#include <algorithm>
#include <cstdint>
#include <span>
#include <utility>

#include "umbra/core/safety.h"
#include "umbra/device/film.h"
#include "umbra/device/pass_ranges.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

namespace {

// Adds to `left` the passes of `range` that no range of `off`, sorted and
// disjoint, holds.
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
    const std::uint64_t before = held.passes();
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
  const std::uint64_t before = returned_.passes();
  returned_.Add(returned);
  UMBRA_ASSERT(returned_.passes() == before + returned.passes(),
               "a pass is in one place at a time: a returned pass is held "
               "by no render node until it is handed out again, so those "
               "the render node held add to the returned ones");
  return returned;
}

device::PassRanges PassLedger::Held(std::uint32_t render_node) const {
  const auto found = held_.find(render_node);
  return found == held_.end() ? device::PassRanges() : found->second;
}

std::uint64_t PassLedger::PassesLeft() const {
  return returned_.passes() + (counter_.count() - counter_.taken());
}

bool PassLedger::HasPassesLeft() const {
  return returned_.passes() > 0 || counter_.taken() < counter_.count();
}

bool PassLedger::IsHeld() const { return !held_.empty(); }

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END
