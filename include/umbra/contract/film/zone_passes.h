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
// Two zones of one set share no image tile. Passes that arrive for a part of a
// zone split it: the part holds the passes of both, and the rest keeps its own.
// The coordinator node hands out its zones whole, and a device that renders a
// zone may hand over its film when some of the zone's image tiles hold more
// passes than others
// (docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md). So a
// film's zones may be parts of the zones handed out:
//
//   handed out    0 ──────────────────── 16     passes 0–63
//   a film        0 ──── 3 ─ 4               passes 0–63, then 0–15
//
// Two neighbouring zones that hold the same passes join into one, so each set
// has one way to be written. Readers of the network and of checkpoints refuse
// zones that overlap or are out of order.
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

  // Adds the passes of `ranges` to the image tiles of `zone`, splitting the
  // zones that it covers in part. An empty zone or no pass adds nothing.
  void Add(product::Zone zone, const PassRanges& ranges);
  // Adds every pass of every zone of `other`.
  void Add(const ZonePasses& other);

  // The zones and their passes, sorted by their first image tile. Each holds
  // a pass, no two share an image tile, and two neighbours hold other passes.
  [[nodiscard]] std::span<const ZoneRanges> zones() const UMBRA_LIFETIMEBOUND {
    return zones_;
  }
  // The passes that every image tile of `zone` holds; none when one of them is
  // in no zone of the set.
  [[nodiscard]] PassRanges In(product::Zone zone) const;
  // Whether the set holds no pass.
  [[nodiscard]] bool IsEmpty() const { return zones_.empty(); }

  friend bool operator==(const ZonePasses& left,
                         const ZonePasses& right) = default;

 private:
  // Adds `zone` and its `ranges` after the zones held, which end at or before
  // its first image tile. Joins it to the last zone when the two meet and hold
  // the same passes.
  void Append(product::Zone zone, const PassRanges& ranges);

  // Lays `left` over `right`, image tile by image tile, and gives the set of
  // the passes that `combine` makes of the passes of each, callable as
  // PassRanges(const PassRanges&, const PassRanges&).
  template <typename Combine>
  friend ZonePasses Overlay(const ZonePasses& left, const ZonePasses& right,
                            const Combine& combine);

  // See zones().
  std::vector<ZoneRanges> zones_;
};

// The passes that a device lost as it failed: it took them, and no film of them
// reaches the host
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
struct LostPasses {
  // The passes lost, in each zone.
  ZonePasses ranges;
  // The passes of `ranges` that the device rendered before it failed, as
  // passes of image tiles. Its feed heard of each of them
  // (include/umbra/contract/pass/pass_feed.h), and a render node's heartbeats
  // counted them as finished.
  base::quantity::ImageTilePassTotal finished;
};

// The passes of `from` that `removed` does not hold, image tile by image tile.
[[nodiscard]] ZonePasses Without(const ZonePasses& from,
                                 const ZonePasses& removed);

// Whether no pixel holds a pass in both `left` and `right`: wherever a zone of
// one shares image tiles with a zone of the other, the two hold no pass in
// common. Two films whose passes are apart may be joined.
[[nodiscard]] bool CanJoin(const ZonePasses& left, const ZonePasses& right);

// Whether `whole` holds every pass of every image tile of `part`.
[[nodiscard]] bool Contains(const ZonePasses& whole, const ZonePasses& part);

// The passes of every image tile of `set`, added up: each zone's passes, as
// many times as it has image tiles.
[[nodiscard]] base::quantity::ImageTilePassTotal ImageTilePasses(
    const ZonePasses& set);

// The fewest passes that an image tile of `image` holds in `set`: 0 when one of
// them is in no zone of `set`.
[[nodiscard]] base::quantity::PassCount LeastPasses(const ZonePasses& set,
                                                    product::Zone image);

}  // namespace umbra::contract::film

UMBRA_ASSUME_NONNULL_END
