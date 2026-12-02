// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The out-of-line members of PassRanges, the passes a film holds; see
// include/umbra/device/pass_ranges.h.
//
// PassRanges keeps its ranges sorted by their first pass: a batch is
// inserted where it belongs, then merged with the range before it and
// those after it that it touches or overlaps, so that no two ranges
// touch.

#include "umbra/device/pass_ranges.h"

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <iterator>

#include "umbra/device/film.h"

namespace umbra::device {

PassRanges::PassRanges(std::initializer_list<PassBatch> ranges) {
  for (const PassBatch& range : ranges) {
    Add(range);
  }
}

void PassRanges::Add(PassBatch batch) {
  if (batch.IsEmpty()) {
    return;
  }
  // The first range that ends at or after the batch's first pass: the
  // first the batch may touch.
  const auto first =
      std::ranges::lower_bound(ranges_, batch.first, {}, &PassBatch::end);
  // Past the last range the batch touches.
  auto last = first;
  while (last != ranges_.end() && last->first <= batch.end) {
    ++last;
  }
  if (first == last) {
    ranges_.insert(first, batch);
    passes_ += batch.size();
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
  ranges_.erase(std::next(first), last);
}

void PassRanges::Reserve(std::size_t ranges) { ranges_.reserve(ranges); }

void PassRanges::Add(const PassRanges& other) {
  for (const PassBatch& range : other.ranges_) {
    Add(range);
  }
}

bool operator==(const PassRanges& left, const PassRanges& right) {
  return std::ranges::equal(left.ranges_, right.ranges_,
                            [](const PassBatch& one, const PassBatch& other) {
                              return one.first == other.first &&
                                     one.end == other.end;
                            });
}

}  // namespace umbra::device
