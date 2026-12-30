// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A range of bytes, from a minimum to a maximum, and such a range for each kind
// of a device's memory. A device's estimate of a frame gives them
// (include/umbra/device/pipeline/memory_estimate.h). This file owns what a
// range of bytes means.
//
// The problem. Before a frame is committed, a device can say what it would
// hold. Some of it the device knows to the byte: the copies of the prims, which
// it lays out itself, and the device film. Some of it depends on a library that
// builds it, such as the structures that Embree builds over the triangles of a
// mesh. Their size is known only once they are built. A single number for those
// would be a guess, and a guess that says that a frame fits, and is wrong,
// fails the run hours later.
//
// The solution. Each estimate is a range. The device holds at least the
// minimum, and at most the maximum. Where the bytes are known, the two are the
// same number. A range of 2 to 3 GiB says that a device of 4 GiB fits the
// frame, that one of 1 GiB does not, and that of one of 2.5 GiB it cannot tell:
//
//   0         1         2         3         4 GiB
//   ├─────────┼─────────┼═════════╪─────────┤
//             │         └ minimum ┘ maximum │
//      1 GiB: too small     2.5 GiB: ?    4 GiB: it fits
//
// Ranges add up: the frame's range is the sum of its parts' minimums to the
// sum of their maximums.

#pragma once

#include <array>
#include <cstddef>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/commit_figures.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::metric {

// The bytes that something takes, as a range: at least `minimum`, and at most
// `maximum`. The minimum is never above the maximum.
struct ByteRange {
  // The fewest bytes it takes.
  base::quantity::Bytes minimum{0};
  // The most bytes it takes.
  base::quantity::Bytes maximum{0};

  // The range of `bytes` alone, for bytes that are known.
  [[nodiscard]] static constexpr ByteRange Exactly(
      base::quantity::Bytes bytes) {
    return {.minimum = bytes, .maximum = bytes};
  }

  // Whether the minimum is the maximum: the bytes are known.
  [[nodiscard]] constexpr bool IsExact() const { return minimum == maximum; }

  // Whether `bytes` lie within the range, both ends included.
  [[nodiscard]] constexpr bool Contains(base::quantity::Bytes bytes) const {
    return minimum <= bytes && bytes <= maximum;
  }

  // Adds `other`'s minimum to the minimum, and its maximum to the maximum.
  constexpr ByteRange& operator+=(const ByteRange& other) {
    minimum += other.minimum;
    maximum += other.maximum;
    return *this;
  }

  [[nodiscard]] friend constexpr ByteRange operator+(ByteRange lhs,
                                                     const ByteRange& rhs) {
    lhs += rhs;
    return lhs;
  }

  [[nodiscard]] friend constexpr bool operator==(const ByteRange&,
                                                 const ByteRange&) = default;
};

// A range of bytes for each MemoryKind (include/umbra/contract/metric/
// commit_figures.h), as HeldByKind holds the bytes of each.
struct RangeByKind {
  // The range of each kind, by its MemoryKind's value.
  std::array<ByteRange, kMemoryKinds> ranges{};

  // The ranges of bytes that are known, `kinds`: each kind's range is its
  // bytes alone.
  [[nodiscard]] static RangeByKind Exactly(const HeldByKind& kinds) {
    RangeByKind exact;
    for (std::size_t kind = 0; kind < kMemoryKinds; ++kind) {
      exact.ranges.at(kind) = ByteRange::Exactly(kinds.bytes.at(kind));
    }
    return exact;
  }

  // The range of `kind`, to read or to write.
  [[nodiscard]] ByteRange& at(MemoryKind kind) UMBRA_LIFETIMEBOUND {
    return ranges.at(static_cast<std::size_t>(kind));
  }
  [[nodiscard]] const ByteRange& at(MemoryKind kind) const UMBRA_LIFETIMEBOUND {
    return ranges.at(static_cast<std::size_t>(kind));
  }

  // Adds the range of each kind of `other` to the same kind's.
  RangeByKind& operator+=(const RangeByKind& other) {
    for (std::size_t kind = 0; kind < kMemoryKinds; ++kind) {
      ranges.at(kind) += other.ranges.at(kind);
    }
    return *this;
  }

  // The ranges of every kind, summed.
  [[nodiscard]] ByteRange total() const {
    ByteRange sum;
    for (const ByteRange& kind : ranges) {
      sum += kind;
    }
    return sum;
  }

  [[nodiscard]] friend bool operator==(const RangeByKind&,
                                       const RangeByKind&) = default;
};

}  // namespace umbra::contract::metric

UMBRA_ASSUME_NONNULL_END
