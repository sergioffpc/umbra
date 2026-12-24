// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Pass ranges: which sample passes a film holds. This file owns them.
//
// The problem. A sample pass is one sample of every pixel, and a product's
// passes are numbered (include/umbra/contract/pass/pass_counter.h). Each device
// renders some of them into its film. The film holds only their mean
// (include/umbra/contract/film/film_layout.h), and a mean does not say what
// went into it. But two questions need an answer:
//
// - May two films be joined? If both held the same pass, its samples would
//   count twice.
// - What is still to render? When a stopped render goes on from its checkpoint,
//   or a device fails, exactly the passes that no film holds have to be
//   rendered. If one were forgotten, the image would have too few samples.
//
// The solution. Every film travels with the set of its pass numbers. A device
// takes its passes in batches, and other devices take theirs in between. So the
// set of one film is a few runs of numbers with gaps:
//
//   pass     0       4       8       12      16      20
//   cpu0     ████████                ████████            0–3 and 12–15
//   cpu1             ████████                            4–7
//   gpu0                     ████████        ████████    8–11 and 16–19
//
// A PassRanges does not keep every number. It keeps two for each run: its first
// pass, and its end, which is the pass after its last. The set of cpu0 is [0,
// 4) and [12, 16). The ranges are sorted, and between two of them at least one
// pass is missing.
//
// A device film carries its ranges to the host
// (include/umbra/contract/film/host_film.h), a partial film to the coordinator
// node, and a checkpoint keeps them with each film
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).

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

// The passes a film holds: a set of pass numbers, kept as sorted ranges
// [first, end) that neither overlap nor touch. See the file's description.
class PassRanges {
 public:
  // No pass.
  PassRanges() = default;
  // The passes of `ranges`, in any order, overlapping or not.
  PassRanges(std::initializer_list<PassBatch> ranges);

  // Adds the passes of `batch`. A range that it touches or overlaps grows to
  // take it in: [0, 4) and the batch [4, 8) become [0, 8). It allocates only
  // when the batch touches no range. It runs between two batches, off the hot
  // path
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

// The passes of `from` that are not in `removed`. For example, [0, 8) without
// [2, 4) is [0, 2) and [4, 8).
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
