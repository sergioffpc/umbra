// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The passes a film holds, as a set of pass numbers. A device film carries
// them to the host with its means. A checkpoint keeps them with each film.
// The counter of a resumed product hands out the passes they miss
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). See
// include/umbra/contract/pass/pass_counter.h for sample passes and the batches
// devices take them in. See include/umbra/contract/film/host_film.h for the
// films that carry them.

#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::film {

// Is the tag of the ranges of a PassRanges.
struct PassRange {
  using Rep = std::uint64_t;
};

// How many ranges a PassRanges holds, or has room for.
using RangeCount = base::quantity::Count<PassRange>;

// The passes a film holds: a set of pass numbers, kept as sorted, disjoint
// ranges [first, end). A device takes its passes in batches. Between two of
// its batches, other devices take other passes. So the passes of one film
// are rarely one range. With three devices on a product, one device film
// may hold passes 0 to 3, 12 to 15 and 24 to 27.
//
// A checkpoint keeps these ranges with each film
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). A resumed render
// must render exactly the passes no film holds. Two films that held the
// same pass would weigh its samples twice. A pass that no film held would
// be missing from the mean.
class PassRanges {
 public:
  // No pass.
  PassRanges() = default;
  // The passes of `ranges`, in any order, overlapping or not.
  PassRanges(std::initializer_list<PassBatch> ranges);

  // Adds the passes of `batch`. Ranges that touch merge into one. It
  // allocates only when the batch touches no range it holds. It runs
  // between two batches, outside the hot path
  // (docs/adr/0003-no-allocations-on-the-hot-path.md).
  void Add(PassBatch batch);
  // Adds every pass of `other`.
  void Add(const PassRanges& other);
  // Makes room for `ranges` ranges. Adding batches then allocates nothing
  // until the set holds more ranges.
  void Reserve(RangeCount ranges);
  // Empties the set, and keeps its room for ranges. So a device film
  // restarted at zero passes gains its next ranges without allocating.
  void Clear();

  // The set's ranges, sorted by their first pass. No range touches
  // another.
  [[nodiscard]] std::span<const PassBatch> ranges() const UMBRA_LIFETIMEBOUND {
    return ranges_;
  }
  // The passes the set holds: the sum of its ranges' sizes.
  [[nodiscard]] base::quantity::PassCount passes() const { return passes_; }

  // Whether both sets hold the same passes.
  friend bool operator==(const PassRanges& left, const PassRanges& right);

 private:
  // See ranges().
  std::vector<PassBatch> ranges_;
  // See passes().
  base::quantity::PassCount passes_;
};

// The passes of `from` that are not in `removed`.
[[nodiscard]] PassRanges Without(const PassRanges& from,
                                 const PassRanges& removed);

// The passes a device lost as it failed. It took them from its feed, and no
// film the host holds has them
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
// So they are rendered again, by another device.
struct LostPasses {
  // The passes lost.
  PassRanges ranges;
  // The passes of `ranges` that the device rendered before it failed. Its
  // feed heard of each of them (include/umbra/contract/pass/pass_feed.h), and
  // a render node's heartbeats counted them as finished.
  base::quantity::PassCount finished;
};

}  // namespace umbra::contract::film

UMBRA_ASSUME_NONNULL_END
