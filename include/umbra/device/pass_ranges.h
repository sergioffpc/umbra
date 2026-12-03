// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The passes a film holds, as a set of pass numbers: what a device's film
// carries to the host with its means, what a checkpoint keeps with each
// film, and what the counter of a resumed product hands out the rest of
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). See
// include/umbra/device/pass_counter.h for sample passes and the batches
// devices take them in, and include/umbra/device/host_film.h for the films
// that carry them.

#ifndef UMBRA_DEVICE_PASS_RANGES_H_
#define UMBRA_DEVICE_PASS_RANGES_H_

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/film.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// The passes a film holds: a set of pass numbers, kept as sorted, disjoint
// ranges [first, end). A device takes its passes in batches, and between
// two of its batches other devices take others, so the passes of one film
// are rarely one range: a device's film of a product rendered by three
// devices may hold passes 0 to 3, 12 to 15 and 24 to 27. A checkpoint
// keeps these ranges with each film (docs/adr/0026-a-run-is-suspended-to-a-
// checkpoint.md), since a resumed render must render exactly the passes no
// film holds: two films that held the same pass would weigh its samples
// twice, and a pass none held would be missing from the mean.
class PassRanges {
 public:
  // No pass.
  PassRanges() = default;
  // The passes of `ranges`, in any order, overlapping or not.
  PassRanges(std::initializer_list<PassBatch> ranges);

  // Adds the passes of `batch`; ranges that touch merge into one. It
  // allocates only when the batch touches no range it holds, between two
  // batches, outside the hot path
  // (docs/adr/0003-no-allocations-on-the-hot-path.md).
  void Add(PassBatch batch);
  // Adds every pass of `other`.
  void Add(const PassRanges& other);
  // Makes room for `ranges` ranges, so that adding batches allocates
  // nothing until it holds more.
  void Reserve(std::size_t ranges);
  // Holds no pass any more, keeping its room for ranges: a device's film
  // restarted at zero passes gains its next ranges without allocating.
  void Clear();

  // Its ranges, sorted by their first pass, none touching another.
  [[nodiscard]] std::span<const PassBatch> ranges() const UMBRA_LIFETIMEBOUND {
    return ranges_;
  }
  // The passes it holds, the sum of its ranges' sizes.
  [[nodiscard]] std::uint64_t passes() const { return passes_; }
  // The ranges it has room for before adding a batch allocates.
  [[nodiscard]] std::size_t capacity() const { return ranges_.capacity(); }

  // Whether both hold the same passes.
  friend bool operator==(const PassRanges& left, const PassRanges& right);

 private:
  // See ranges().
  std::vector<PassBatch> ranges_;
  // See passes().
  std::uint64_t passes_ = 0;
};

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_PASS_RANGES_H_
