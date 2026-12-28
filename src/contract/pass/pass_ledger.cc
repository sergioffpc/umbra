// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the pass ledger moves passes from place to place.
// include/umbra/contract/pass/pass_ledger.h says what the places are.
//
// 1. Handing out a block. The block comes from the first range of the first
//    zone of returned passes, cut to the block's size, and to the zone of the
//    ledger that holds its first image tile. With none returned, it
//    comes in the same way from the passes never handed out, which start as
//    every pass of every zone less those folded in a checkpoint.
// 2. Moving the passes:
//    a. A block handed out is added to what its render node holds.
//    b. The passes of a folded film are taken off what their render node holds.
//    c. All that a lost render node holds goes to the returned passes.
//    d. When a render node loses only some passes, those of them that it holds
//       go to the returned passes.
// 3. Checking a film (IsHolding). Does the render node hold every pass that the
//    film names, in the same zone? Nothing of the film may be left once what
//    the render node holds is taken out of it.
// 4. Checking the ledger itself. A pass is in one place at a time. So a block
//    adds all its passes to those its render node holds, and the passes that a
//    render node gives back all add to the returned ones. The code asserts
//    both. A pass that was in two places would be rendered twice, and its
//    samples would count twice in the image.

#include "umbra/contract/pass/pass_ledger.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/product/image_tiles.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {
namespace {

// The passes of the samples of a pixel: those of the samples per pixel.
film::PassRanges EveryPass(base::quantity::SampleCount samples_per_pixel) {
  const film::PassBatch every{
      .first = base::quantity::PassIndex(0),
      .end = base::quantity::PassIndex(0) +
             base::quantity::PassesOf(samples_per_pixel),
  };
  return film::PassRanges{every};
}

// The zone of `zones`, sorted and apart, that holds the image tile `tile`;
// none when no zone does.
std::optional<product::Zone> ZoneHolding(std::span<const product::Zone> zones,
                                         base::quantity::ImageTileIndex tile) {
  const auto found = std::ranges::find_if(zones, [tile](product::Zone zone) {
    return zone.first <= tile && tile < zone.end;
  });
  return found == zones.end() ? std::nullopt
                              : std::optional<product::Zone>(*found);
}

// Cuts a block of at most `size` passes from the first range of the first zone
// of `from`, and takes its passes out of `from`. The block ends where the zone
// of `zones` that holds its first image tile ends. Empty when `from` holds
// none.
Block CutFront(film::ZonePasses& from, std::span<const product::Zone> zones,
               base::quantity::PassCount size) {
  if (from.IsEmpty()) {
    return {};
  }
  const film::ZoneRanges& front = from.zones().front();
  const film::PassBatch range = front.ranges.ranges().front();
  const std::optional<product::Zone> cut = ZoneHolding(zones, front.zone.first);
  UMBRA_ASSERT(cut.has_value(),
               "the ledger holds passes only of the zones it was made with");
  const Block block{
      .zone =
          {
              .first = front.zone.first,
              .end = std::min(front.zone.end, cut->end),
          },
      .passes =
          {
              .first = range.first,
              .end = range.first + std::min(size, range.size()),
          },
  };
  from = film::Without(
      from, film::ZonePasses(block.zone, film::PassRanges{block.passes}));
  return block;
}

// Cuts from `from` a zone of the image tiles that `work` covers with the
// first range of passes of its first zone, at least one, and takes those
// passes out of `from`. The zone ends where the zone of `from` ends, and where
// the zone of `zones` that holds its first image tile ends. Empty when `from`
// holds none.
Block CutZone(film::ZonePasses& from, std::span<const product::Zone> zones,
              base::quantity::ImageTilePassTotal work) {
  if (from.IsEmpty()) {
    return {};
  }
  const film::ZoneRanges& front = from.zones().front();
  const film::PassBatch range = front.ranges.ranges().front();
  const std::optional<product::Zone> cut = ZoneHolding(zones, front.zone.first);
  UMBRA_ASSERT(cut.has_value(),
               "the ledger holds passes only of the zones it was made with");
  const std::uint64_t covered =
      std::max<std::uint64_t>(work.Value() / range.size().Value(), 1);
  const std::uint64_t most =
      (std::min(front.zone.end, cut->end) - front.zone.first).Value();
  const Block block{
      .zone =
          {
              .first = front.zone.first,
              .end = front.zone.first +
                     base::quantity::ImageTileCount(
                         static_cast<std::uint32_t>(std::min(covered, most))),
          },
      .passes = range,
  };
  from = film::Without(
      from, film::ZonePasses(block.zone, film::PassRanges{block.passes}));
  return block;
}

}  // namespace

PassLedger::PassLedger(base::quantity::SampleCount samples_per_pixel,
                       std::span<const product::Zone> zones,
                       const film::ZonePasses& folded)
    : zones_(zones.begin(), zones.end()) {
  std::ranges::sort(zones_, {}, &product::Zone::first);
  const film::PassRanges every = EveryPass(samples_per_pixel);
  film::ZonePasses all;
  for (const product::Zone zone : zones) {
    all.Add(zone, every);
  }
  left_ = film::Without(all, folded);
}

Block PassLedger::Take(base::identity::RenderNodeId render_node,
                       base::quantity::PassCount size) {
  // A block holds at least one pass.
  const base::quantity::PassCount asked =
      std::max(size, base::quantity::PassCount(1));
  const Block block = returned_.IsEmpty() ? CutFront(left_, zones_, asked)
                                          : CutFront(returned_, zones_, asked);
  Hold(render_node, block);
  return block;
}

void PassLedger::Hold(base::identity::RenderNodeId render_node,
                      const Block& block) {
  if (block.IsEmpty()) {
    return;
  }
  film::ZonePasses& held = held_[render_node];
  const film::ZonePasses taken(block.zone, film::PassRanges{block.passes});
  UMBRA_ASSERT(film::CanJoin(held, taken),
               "a pass is in one place at a time: the passes never handed "
               "out and the returned ones hold no pass a render node holds");
  held.Add(taken);
}

Block PassLedger::TakeZone(base::identity::RenderNodeId render_node,
                           base::quantity::ImageTilePassTotal work) {
  const Block block = returned_.IsEmpty() ? CutZone(left_, zones_, work)
                                          : CutZone(returned_, zones_, work);
  Hold(render_node, block);
  return block;
}

void PassLedger::Folded(base::identity::RenderNodeId render_node,
                        const film::ZonePasses& passes) {
  const auto found = held_.find(render_node);
  if (found == held_.end()) {
    return;
  }
  found->second = film::Without(found->second, passes);
  if (found->second.IsEmpty()) {
    held_.erase(found);
  }
}

film::ZonePasses PassLedger::Return(base::identity::RenderNodeId render_node) {
  const auto found = held_.find(render_node);
  if (found == held_.end()) {
    return {};
  }
  film::ZonePasses returned = std::move(found->second);
  held_.erase(found);
  UMBRA_ASSERT(film::CanJoin(returned_, returned),
               "a pass is in one place at a time: a returned pass is held by "
               "no render node until it is handed out again");
  returned_.Add(returned);
  return returned;
}

film::ZonePasses PassLedger::Return(base::identity::RenderNodeId render_node,
                                    const film::ZonePasses& lost) {
  const auto found = held_.find(render_node);
  if (found == held_.end()) {
    return {};
  }
  // The passes of `lost` that the render node holds.
  film::ZonePasses returned =
      film::Without(lost, film::Without(lost, found->second));
  found->second = film::Without(found->second, returned);
  if (found->second.IsEmpty()) {
    held_.erase(found);
  }
  UMBRA_ASSERT(film::CanJoin(returned_, returned),
               "a pass is in one place at a time: the passes returned were "
               "held by the render node, so none of them is returned yet");
  returned_.Add(returned);
  return returned;
}

bool PassLedger::IsHolding(base::identity::RenderNodeId render_node,
                           const film::ZonePasses& passes) const {
  const auto found = held_.find(render_node);
  return found == held_.end() ? passes.IsEmpty()
                              : film::Contains(found->second, passes);
}

base::quantity::PassCount PassLedger::NextPasses() const {
  const film::ZonePasses& next = returned_.IsEmpty() ? left_ : returned_;
  return next.IsEmpty() ? base::quantity::PassCount()
                        : next.zones().front().ranges.ranges().front().size();
}

base::quantity::ImageTilePassTotal PassLedger::PassesLeft() const {
  return film::ImageTilePasses(returned_) + film::ImageTilePasses(left_);
}

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
