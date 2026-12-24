// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a set of passes takes a batch, and how one set is taken out of another.
// See include/umbra/contract/film/pass_ranges.h.
//
// Add takes a batch in three steps. Say that the set holds [0, 4), [12, 16) and
// [24, 28), and the batch is [4, 12):
//
// 1. Find the first range that ends at or after the batch's first pass. Here it
//    is [0, 4), which ends where the batch starts. The ranges are sorted, so a
//    binary search finds it. Every range before it ends before the batch, and
//    stays as it is.
// 2. From there on, take the ranges that start at or before the batch's end:
//    here [0, 4) and [12, 16). They touch or overlap the batch, and become one
//    range with it: [0, 16). When the batch touches none, Add inserts it as a
//    range of its own.
// 3. Assert that the new range touches neither neighbor. Two ranges that
//    overlapped would count their passes twice in passes(). The render would
//    then seem to have rendered more passes than it has.

#include "umbra/contract/film/pass_ranges.h"

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"

namespace umbra::contract::film {
namespace {

// Whether the range at `position` in `ranges` touches neither the range
// before it nor the range after it. At least one pass lies between each
// two.
bool IsApart(const std::vector<PassBatch>& ranges, std::size_t position) {
  const PassBatch range = ranges.at(position);
  return (position == 0 || ranges.at(position - 1).end < range.first) &&
         (position + 1 == ranges.size() ||
          range.end < ranges.at(position + 1).first);
}

// Adds to `left` the passes of `range` that no range of `off` holds. The
// ranges of `off` are sorted and disjoint.
void AddUncovered(PassBatch range, std::span<const PassBatch> off,
                  PassRanges& left) {
  base::quantity::PassIndex first = range.first;
  for (const PassBatch& cut : off) {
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

PassRanges::PassRanges(std::initializer_list<PassBatch> ranges) {
  for (const PassBatch& range : ranges) {
    Add(range);
  }
}

void PassRanges::Add(PassBatch batch) {
  if (batch.IsEmpty()) {
    return;
  }
  // The first range that ends at or after the batch's first pass. It is
  // the first range the batch may touch.
  const auto first =
      std::ranges::lower_bound(ranges_, batch.first, {}, &PassBatch::end);
  // Past the last range the batch touches.
  auto last = first;
  while (last != ranges_.end() && last->first <= batch.end) {
    ++last;
  }
  if (first == last) {
    const auto added = ranges_.insert(first, batch);
    passes_ += batch.size();
    UMBRA_ASSERT(
        IsApart(ranges_, static_cast<std::size_t>(added - ranges_.begin())),
        "the batch goes before the first range that does not end "
        "before it, and touches none, so its neighbours do not "
        "touch it");
    return;
  }
  const PassBatch merged{
      .first = std::min(batch.first, first->first),
      .end = std::max(batch.end, std::prev(last)->end),
  };
  for (auto range = first; range != last; ++range) {
    passes_ -= range->size();
  }
  passes_ += merged.size();
  *first = merged;
  const auto index = static_cast<std::size_t>(first - ranges_.begin());
  ranges_.erase(std::next(first), last);
  UMBRA_ASSERT(IsApart(ranges_, index),
               "every range the batch touches merges into one, and the "
               "ranges were apart before, so the merge touches no other");
}

void PassRanges::Reserve(RangeCount ranges) {
  ranges_.reserve(static_cast<std::size_t>(ranges.Value()));
}

void PassRanges::Clear() {
  ranges_.clear();
  passes_ = base::quantity::PassCount();
}

void PassRanges::Add(const PassRanges& other) {
  for (const PassBatch& range : other.ranges_) {
    Add(range);
  }
}

PassRanges Without(const PassRanges& from, const PassRanges& removed) {
  PassRanges left;
  for (const PassBatch& range : from.ranges()) {
    AddUncovered(range, removed.ranges(), left);
  }
  return left;
}

bool operator==(const PassRanges& left, const PassRanges& right) {
  return std::ranges::equal(left.ranges_, right.ranges_,
                            [](const PassBatch& one, const PassBatch& other) {
                              return one.first == other.first &&
                                     one.end == other.end;
                            });
}

}  // namespace umbra::contract::film
