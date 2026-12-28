// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a set of zone passes takes passes, and how two sets compare. See
// include/umbra/contract/film/zone_passes.h.
//
// The zones of a set are few: one for a film of the whole image, and the zones
// of a frame's cut at most. So each function goes through them in order, and
// needs no search.

#include "umbra/contract/film/zone_passes.h"

#include <algorithm>
#include <optional>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::film {

ZonePasses::ZonePasses(product::Zone zone, const PassRanges& ranges) {
  Add(zone, ranges);
}

void ZonePasses::Add(product::Zone zone, const PassRanges& ranges) {
  if (zone.IsEmpty() || ranges.ranges().empty()) {
    return;
  }
  UMBRA_EXPECTS(CanTake(zone),
                "a set takes only its own zones and those apart from them, so "
                "no two of its zones share an image tile");
  const auto found = std::ranges::find(zones_, zone, &ZoneRanges::zone);
  if (found != zones_.end()) {
    found->ranges.Add(ranges);
    return;
  }
  const auto before = std::ranges::find_if(
      zones_,
      [zone](const ZoneRanges& held) { return zone.end <= held.zone.first; });
  zones_.insert(before, {.zone = zone, .ranges = ranges});
}

void ZonePasses::Add(const ZonePasses& other) {
  for (const ZoneRanges& held : other.zones_) {
    Add(held.zone, held.ranges);
  }
}

bool ZonePasses::CanTake(product::Zone zone) const {
  return std::ranges::all_of(zones_, [zone](const ZoneRanges& held) {
    return held.zone == zone || !product::IsOverlapping(held.zone, zone);
  });
}

PassRanges ZonePasses::In(product::Zone zone) const {
  const auto found = std::ranges::find(zones_, zone, &ZoneRanges::zone);
  return found == zones_.end() ? PassRanges() : found->ranges;
}

ZonePasses Without(const ZonePasses& from, const ZonePasses& removed) {
  ZonePasses left;
  for (const ZoneRanges& held : from.zones()) {
    left.Add(held.zone, Without(held.ranges, removed.In(held.zone)));
  }
  return left;
}

bool CanJoin(const ZonePasses& left, const ZonePasses& right) {
  return std::ranges::all_of(left.zones(), [&right](const ZoneRanges& one) {
    return std::ranges::all_of(right.zones(), [&one](const ZoneRanges& other) {
      return !product::IsOverlapping(one.zone, other.zone) ||
             Without(one.ranges, other.ranges) == one.ranges;
    });
  });
}

bool Contains(const ZonePasses& whole, const ZonePasses& part) {
  return std::ranges::all_of(part.zones(), [&whole](const ZoneRanges& held) {
    return Without(held.ranges, whole.In(held.zone)).ranges().empty();
  });
}

base::quantity::PassTotal TotalPasses(const ZonePasses& set) {
  base::quantity::PassTotal total;
  for (const ZoneRanges& held : set.zones()) {
    total += base::quantity::TotalOf(held.ranges.passes());
  }
  return total;
}

base::quantity::PassCount LeastPasses(const ZonePasses& set,
                                      product::Zone image) {
  // The zones are sorted and apart, so they cover `image` when each starts
  // where the one before ended, from the image's first image tile on.
  base::quantity::ImageTileIndex covered = image.first;
  std::optional<base::quantity::PassCount> least;
  for (const ZoneRanges& held : set.zones()) {
    if (!product::IsOverlapping(held.zone, image)) {
      continue;
    }
    if (held.zone.first > covered) {
      return {};
    }
    covered = std::max(covered, held.zone.end);
    least =
        std::min(least.value_or(held.ranges.passes()), held.ranges.passes());
  }
  return covered < image.end ? base::quantity::PassCount()
                             : least.value_or(base::quantity::PassCount());
}

}  // namespace umbra::contract::film
