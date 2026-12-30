// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the pass ledger moves passes from place to place.
// src/coordinator/run/pass_ledger.h says what the places are.
//
// The ledger keeps counts of passes for each image tile, never their numbers.
// The numbers follow from the counts. A zone has one holder at a time, and the
// passes of each pixel go in order. So, of an image tile of N passes, the
// folded ones are the first, [0, f), the ones a render node holds come next,
// and the ones returned or never handed out are the last:
//
//   pass       0 ─────── f ────────── f + h ───────── N
//              folded      held by a render node   returned, or never handed
//
// 1. Handing out a zone. The zone comes from the first zone of returned passes
//    that no render node holds a pass of, with all those passes, cut to the
//    work asked, and to the zone of the ledger that holds its first image
//    tile. With none, it comes in the same way from the passes never handed
//    out, which start as every pass of every zone less those folded in a
//    checkpoint. Its passes are the last ones of each image tile: [N − c, N)
//    for c passes.
// 2. Moving the passes:
//    a. A zone handed out is added to what its render node holds.
//    b. The passes of a folded film are taken off what their render node holds.
//    c. All that a lost render node holds goes to the returned passes.
//    d. When a render node loses only some passes, those of them that it holds
//       go to the returned passes. They are the last ones it holds, since its
//       films hold the first ones.
// 3. Waiting for a film. Returned passes of an image tile wait while a render
//    node still holds passes of it: a film of those comes first, and folds
//    the passes before them.
// 4. Checking a film (IsHolding). Does the render node hold as many passes as
//    the film names, in each image tile?
// 5. Checking the ledger itself. A pass is in one place at a time. So a zone
//    handed out holds image tiles that no render node holds a pass of. The code
//    asserts it. A pass that was in two places would be rendered twice, and
//    its samples would count twice in the image.

#include "pass_ledger.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/product/image_tiles.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {
namespace {

// The zone of `zones`, sorted and apart, that holds the image tile `tile`;
// none when no zone does.
std::optional<contract::product::Zone> ZoneHolding(
    std::span<const contract::product::Zone> zones,
    base::quantity::ImageTileIndex tile) {
  const auto found =
      std::ranges::find_if(zones, [tile](contract::product::Zone zone) {
        return zone.first <= tile && tile < zone.end;
      });
  return found == zones.end() ? std::nullopt
                              : std::optional<contract::product::Zone>(*found);
}

// Cuts from `from` a zone of the image tiles that `work` covers with the
// passes of its first zone, at least one, and takes those passes out of
// `from`. The passes are the last ones of the `samples_per_pixel`. The zone
// ends where the zone of `from` ends, and where the zone of `zones` that holds
// its first image tile ends. Empty when `from` holds none.
contract::pass::TakenZone CutZone(
    contract::film::ZonePasses& from,
    std::span<const contract::product::Zone> zones,
    base::quantity::PassCount samples_per_pixel,
    base::quantity::ImageTilePassTotal work) {
  if (from.IsEmpty()) {
    return {};
  }
  const contract::film::ZoneCount& front = from.zones().front();
  const std::optional<contract::product::Zone> cut =
      ZoneHolding(zones, front.zone.first);
  UMBRA_ASSERT(cut.has_value(),
               "the ledger holds passes only of the zones it was made with");
  const std::uint64_t covered =
      std::max<std::uint64_t>(work.Value() / front.passes.Value(), 1);
  const std::uint64_t most =
      (std::min(front.zone.end, cut->end) - front.zone.first).Value();
  const base::quantity::PassIndex first =
      base::quantity::PassIndex(0) + (samples_per_pixel - front.passes);
  const contract::pass::TakenZone taken{
      .zone =
          {
              .first = front.zone.first,
              .end = front.zone.first +
                     base::quantity::ImageTileCount(
                         static_cast<std::uint32_t>(std::min(covered, most))),
          },
      .passes = {.first = first, .end = first + front.passes},
  };
  from = contract::film::Without(
      from, contract::film::ZonePasses(taken.zone, front.passes));
  return taken;
}

}  // namespace

PassLedger::PassLedger(base::quantity::SampleCount samples_per_pixel,
                       std::span<const contract::product::Zone> zones,
                       const contract::film::ZonePasses& folded)
    : samples_per_pixel_(base::quantity::PassesOf(samples_per_pixel)),
      zones_(zones.begin(), zones.end()) {
  std::ranges::sort(zones_, {}, &contract::product::Zone::first);
  contract::film::ZonePasses all;
  for (const contract::product::Zone zone : zones) {
    all.Add(zone, samples_per_pixel_);
  }
  left_ = contract::film::Without(all, folded);
}

contract::film::ZonePasses PassLedger::Held() const {
  contract::film::ZonePasses all;
  for (const auto& [render_node, held] : held_) {
    all.Add(held);
  }
  return all;
}

contract::film::ZonePasses PassLedger::Free() const {
  return contract::film::OutsideOf(returned_, Held());
}

contract::pass::TakenZone PassLedger::TakeZone(
    base::identity::RenderNodeId render_node,
    base::quantity::ImageTilePassTotal work) {
  contract::film::ZonePasses free = Free();
  const contract::pass::TakenZone taken =
      free.IsEmpty() ? CutZone(left_, zones_, samples_per_pixel_, work)
                     : CutZone(free, zones_, samples_per_pixel_, work);
  if (taken.IsEmpty()) {
    return taken;
  }
  const contract::film::ZonePasses passes(taken.zone, taken.passes.size());
  UMBRA_ASSERT(contract::film::OutsideOf(passes, Held()) == passes,
               "a pass is in one place at a time: no render node holds a "
               "pass of an image tile handed out");
  returned_ = contract::film::Without(returned_, passes);
  held_[render_node].Add(passes);
  return taken;
}

void PassLedger::Folded(base::identity::RenderNodeId render_node,
                        const contract::film::ZonePasses& passes) {
  const auto found = held_.find(render_node);
  if (found == held_.end()) {
    return;
  }
  found->second = contract::film::Without(found->second, passes);
  if (found->second.IsEmpty()) {
    held_.erase(found);
  }
}

contract::film::ZonePasses PassLedger::Return(
    base::identity::RenderNodeId render_node) {
  const auto found = held_.find(render_node);
  if (found == held_.end()) {
    return {};
  }
  contract::film::ZonePasses returned = std::move(found->second);
  held_.erase(found);
  returned_.Add(returned);
  return returned;
}

contract::film::ZonePasses PassLedger::Return(
    base::identity::RenderNodeId render_node,
    const contract::film::ZonePasses& lost) {
  const auto found = held_.find(render_node);
  if (found == held_.end()) {
    return {};
  }
  // The passes of `lost` that the render node holds.
  contract::film::ZonePasses returned = contract::film::Without(
      lost, contract::film::Without(lost, found->second));
  found->second = contract::film::Without(found->second, returned);
  if (found->second.IsEmpty()) {
    held_.erase(found);
  }
  returned_.Add(returned);
  return returned;
}

bool PassLedger::IsHolding(base::identity::RenderNodeId render_node,
                           const contract::film::ZonePasses& passes) const {
  const auto found = held_.find(render_node);
  return found == held_.end() ? passes.IsEmpty()
                              : contract::film::Contains(found->second, passes);
}

base::quantity::PassCount PassLedger::NextPasses() const {
  const contract::film::ZonePasses free = Free();
  const contract::film::ZonePasses& next = free.IsEmpty() ? left_ : free;
  return next.IsEmpty() ? base::quantity::PassCount()
                        : next.zones().front().passes;
}

base::quantity::ImageTilePassTotal PassLedger::PassesLeft() const {
  return contract::film::ImageTilePasses(returned_) +
         contract::film::ImageTilePasses(left_);
}

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
