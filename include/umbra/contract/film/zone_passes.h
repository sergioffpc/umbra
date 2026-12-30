// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Zone passes: how many sample passes a film holds in each zone of its image.
// This file owns them.
//
// The problem. The coordinator node hands out the work of a product as zones of
// image tiles, each with every pass left of its image tiles
// (include/umbra/contract/product/image_tiles.h,
// include/umbra/contract/pass/zone_feed.h). So a film may hold some passes in
// one part of the image and more, or none, in another. A film of the whole
// image still holds one mean and one count per pixel
// (include/umbra/contract/film/film_layout.h), and a pixel that no zone of the
// film covers has a count of 0. A film that crosses the network holds the
// pixels of its zones alone (include/umbra/contract/film/zone_pixels.h). Two
// questions need an answer for each image tile:
//
// - How many passes does a film hold there?
// - What is still to render, in which part of the image?
//
// The solution. A zone has one holder at a time, and a device renders the
// passes of a pixel in order
// (docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md). So the
// passes of an image tile that the image holds are always its first ones,
// [0, n), and those of a film are the next ones after them. A count says which:
// a film travels with the number of passes of each of its zones. For example, a
// film of three zones:
//
//   image tiles   0 ─────── 8 ─────── 16 ────── 24
//   passes        16                  4
//
// holds 16 passes in the zone [0, 8), none in [8, 16), and 4 in [16, 24).
//
// Two zones of one set share no image tile. Passes that arrive for a part of a
// zone split it: the part holds the passes of both, and the rest keeps its own.
// A device that renders a zone may hand over its film when some of the zone's
// image tiles hold more passes than others. So a film's zones may be parts of
// the zones handed out:
//
//   handed out    0 ──────────────────── 16     64 passes
//   a film        0 ──── 3 ─ 4               64 passes, then 16
//
// Two neighbouring zones that hold as many passes join into one, so each set
// has one way to be written. Readers of the network and of checkpoints refuse
// zones that overlap or are out of order.
//
// The passes of a whole image are one zone that holds every image tile.

#pragma once

#include <optional>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/image_tiles.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::film {

// The passes a set holds in one zone.
struct ZoneCount {
  // The zone; it holds at least one image tile.
  product::Zone zone;
  // The passes of each of its image tiles; at least one.
  base::quantity::PassCount passes;

  friend bool operator==(const ZoneCount& left,
                         const ZoneCount& right) = default;
};

// The passes a film holds in each zone of its image. See the file's
// description.
class ZonePasses {
 public:
  // No pass in any zone.
  ZonePasses() = default;
  // `passes` passes in each image tile of `zone`. None when either is empty.
  ZonePasses(product::Zone zone, base::quantity::PassCount passes);

  // Adds `passes` passes to each image tile of `zone`, splitting the zones
  // that it covers in part. An empty zone or no pass adds nothing.
  //
  // Add does not check that the passes of an image tile still fit their
  // count, and a sum that does not fit wraps (see Sum, below). Its callers
  // add zones that lie apart, or passes that a pass ledger or a film has
  // checked, which are at most the product's samples per pixel. Passes of a
  // message that nothing has checked add through Sum.
  void Add(product::Zone zone, base::quantity::PassCount passes);
  // Adds the passes of every zone of `other`, as Add of one zone does.
  void Add(const ZonePasses& other);

  // The zones and their passes, sorted by their first image tile. Each holds
  // a pass, no two share an image tile, and two neighbours that meet hold
  // other counts.
  [[nodiscard]] std::span<const ZoneCount> zones() const UMBRA_LIFETIMEBOUND {
    return zones_;
  }
  // The fewest passes that an image tile of `zone` holds: 0 when one of them
  // is in no zone of the set.
  [[nodiscard]] base::quantity::PassCount In(product::Zone zone) const;
  // Whether the set holds no pass.
  [[nodiscard]] bool IsEmpty() const { return zones_.empty(); }

  friend bool operator==(const ZonePasses& left,
                         const ZonePasses& right) = default;

 private:
  // Adds `zone` and its `passes` after the zones held, which end at or before
  // its first image tile. Joins it to the last zone when the two meet and hold
  // as many passes.
  void Append(product::Zone zone, base::quantity::PassCount passes);

  // Lays `left` over `right`, image tile by image tile, and gives the set of
  // the counts that `combine` makes of the counts of each, callable as
  // PassCount(PassCount, PassCount). An image tile in no zone of a set counts
  // 0 there.
  template <typename Combine>
  friend ZonePasses Overlay(const ZonePasses& left, const ZonePasses& right,
                            const Combine& combine);

  // See zones().
  std::vector<ZoneCount> zones_;
};

// The passes that a device lost as it failed: it took them, and no film of them
// reaches the host
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
struct LostPasses {
  // The passes lost, in each zone: the last ones that the device took of
  // each image tile.
  ZonePasses passes;
  // The passes of `passes` that the device rendered before it failed, as
  // passes of image tiles. Its feed heard of each of them
  // (include/umbra/contract/pass/pass_feed.h), and a render node's heartbeats
  // counted them as finished.
  base::quantity::ImageTilePassTotal finished;
};

// The passes of `one` and of `other` together, image tile by image tile, as
// ZonePasses::Add gives them. None when the passes of an image tile are more
// than their count holds.
//
// The counts of a message from the network may be any number. The count of
// the passes of one image tile (base::quantity::PassCount) has 32 bits, and a
// sum that needs more wraps: 4294967295 passes and 1 more make 0.
//
// The coordinator node asks its pass ledger whether a render node holds the
// passes that it says it lost, together with those of its film that is
// arriving (PassLedger::IsHolding, include/umbra/contract/pass/pass_ledger.h).
// The true sum is more than the render node holds, and the answer is no. A
// sum that wrapped is a few passes, and the answer is yes. So what adds the
// counts of a message to others asks for the sum here, and refuses the message
// that has none.
[[nodiscard]] std::optional<ZonePasses> Sum(const ZonePasses& one,
                                            const ZonePasses& other);

// The passes of `from` less those of `removed`, image tile by image tile, and
// none where `removed` holds more.
[[nodiscard]] ZonePasses Without(const ZonePasses& from,
                                 const ZonePasses& removed);

// The zones of `set` where `other` holds no pass, with their passes.
[[nodiscard]] ZonePasses OutsideOf(const ZonePasses& set,
                                   const ZonePasses& other);

// Whether `whole` holds at least as many passes as `part` in every image tile.
[[nodiscard]] bool Contains(const ZonePasses& whole, const ZonePasses& part);

// The passes of every image tile of `set`, added up: each zone's passes, as
// many times as it has image tiles.
[[nodiscard]] base::quantity::ImageTilePassTotal ImageTilePasses(
    const ZonePasses& set);

}  // namespace umbra::contract::film

UMBRA_ASSUME_NONNULL_END
