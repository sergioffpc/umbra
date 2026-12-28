// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Zone passes: which sample passes a film holds in each zone of its image.
// This file owns them.
//
// The problem. The coordinator node hands out the work of a product as zones of
// image tiles, each with a range of passes
// (include/umbra/contract/product/image_tiles.h,
// include/umbra/contract/pass/blocks.h). So a film may hold some passes in one
// part of the image and other passes, or none, in another. A film of the whole
// image still holds one mean and one count per pixel
// (include/umbra/contract/film/film_layout.h), and a pixel that no zone of the
// film covers has a count of 0. The same two questions as for the passes alone
// need an answer (include/umbra/contract/film/pass_ranges.h), now for each
// pixel:
//
// - May two films be joined? Not if a pixel would hold one pass twice.
// - What is still to render, in which part of the image?
//
// The solution. A film travels with the passes of each of its zones: a zone,
// and the PassRanges of that zone. For example, a film that joined three
// blocks:
//
//   image tiles   0 ─────── 8 ─────── 16 ────── 24
//   passes        0–7                 0–3
//   passes        16–23
//
// holds the passes [0, 8) and [16, 24) in the zone [0, 8), none in [8, 16), and
// [0, 4) in [16, 24).
//
// Two zones of one set share no image tile: passes that arrive for a zone that
// the set holds join its ranges, and a zone apart from all of the set's gets
// ranges of its own. The coordinator node cuts each product into the same zones
// for the whole frame, so every set of the frame holds zones of that one cut.
// A set does not take a zone that overlaps one of its own and differs from it
// (CanTake). Readers of the network and of checkpoints refuse such a set.
//
// The passes of a whole image are one zone that holds every image tile.

#pragma once

#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/product/image_tiles.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::film {

// The passes a set holds in one zone.
struct ZoneRanges {
  // The zone; it holds at least one image tile.
  product::Zone zone;
  // Its passes; at least one.
  PassRanges ranges;

  friend bool operator==(const ZoneRanges& left,
                         const ZoneRanges& right) = default;
};

// The passes a film holds in each zone of its image. See the file's
// description.
class ZonePasses {
 public:
  // No pass in any zone.
  ZonePasses() = default;
  // The passes of `ranges` in `zone`. None when either is empty.
  ZonePasses(product::Zone zone, const PassRanges& ranges);

  // Adds the passes of `ranges` to `zone`, which the set can take (CanTake). An
  // empty zone or no pass adds nothing.
  void Add(product::Zone zone, const PassRanges& ranges);
  // Adds every pass of every zone of `other`, whose zones the set can take.
  void Add(const ZonePasses& other);

  // Whether the set may take passes of `zone`: the set holds `zone`, or none
  // of its zones shares an image tile with `zone`.
  [[nodiscard]] bool CanTake(product::Zone zone) const;

  // The zones and their passes, sorted by their first image tile. Each holds
  // a pass, and no two share an image tile.
  [[nodiscard]] std::span<const ZoneRanges> zones() const UMBRA_LIFETIMEBOUND {
    return zones_;
  }
  // The passes of `zone`; none when the set does not hold it.
  [[nodiscard]] PassRanges In(product::Zone zone) const;
  // Whether the set holds no pass.
  [[nodiscard]] bool IsEmpty() const { return zones_.empty(); }

  friend bool operator==(const ZonePasses& left,
                         const ZonePasses& right) = default;

 private:
  // See zones().
  std::vector<ZoneRanges> zones_;
};

// The passes of `from` that `removed` does not hold in the same zone. Each zone
// of `removed` is one of `from`'s or shares no image tile with them.
[[nodiscard]] ZonePasses Without(const ZonePasses& from,
                                 const ZonePasses& removed);

// Whether no pixel holds a pass in both `left` and `right`: wherever a zone of
// one shares image tiles with a zone of the other, the two hold no pass in
// common. Two films whose passes are apart may be joined.
[[nodiscard]] bool CanJoin(const ZonePasses& left, const ZonePasses& right);

// Whether `whole` holds every pass of every zone of `part`, in the same zone.
[[nodiscard]] bool Contains(const ZonePasses& whole, const ZonePasses& part);

// The passes of every zone of `set`, added up: a pass that two zones hold
// counts twice. For a set of one zone, its passes.
[[nodiscard]] base::quantity::PassTotal TotalPasses(const ZonePasses& set);

// The fewest passes that an image tile of `image` holds in `set`: 0 when one of
// them is in no zone of `set`.
[[nodiscard]] base::quantity::PassCount LeastPasses(const ZonePasses& set,
                                                    product::Zone image);

}  // namespace umbra::contract::film

UMBRA_ASSUME_NONNULL_END
