// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a set of zone passes takes passes, and how two sets compare. See
// include/umbra/contract/film/zone_passes.h.
//
// The zones of a set are few: one for a film of the whole image, and the zones
// of a frame's cut, with the parts that films split off them, at most. So each
// function goes through them in order, and needs no search.
//
// Every function that meets two sets lays one over the other (Overlay). The
// first and the end of every zone of both cut the image tiles into pieces, and
// within a piece each set holds one PassRanges, or none:
//
//   left     0 ───────────── 8
//   right          4 ───────────── 12
//   pieces   0 ─── 4 ─────── 8 ─── 12
//
// Each piece gets what the function makes of the two, and the pieces are
// appended in order, so neighbours that hold the same passes join.

#include "umbra/contract/film/zone_passes.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::film {
namespace {

// The passes common to `left` and `right`.
PassRanges Common(const PassRanges& left, const PassRanges& right) {
  return Without(left, Without(left, right));
}

// The image tile past every zone: the end of a set's last piece.
constexpr base::quantity::ImageTileIndex kPastEvery(
    std::numeric_limits<std::uint32_t>::max());

// Where an overlay stands in the zones of one set: the zone it has not yet
// gone past, if any.
class Cursor {
 public:
  explicit Cursor(
      std::span<const ZoneRanges> zones UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : zones_(zones) {}

  // Whether it has gone past every zone.
  [[nodiscard]] bool IsDone() const { return at_ >= zones_.size(); }

  // The first image tile from `from` on that a zone holds; kPastEvery when
  // none does.
  [[nodiscard]] base::quantity::ImageTileIndex StartFrom(
      base::quantity::ImageTileIndex from) const {
    return IsDone() ? kPastEvery : std::max(from, Zone().first);
  }

  // The first image tile after `first` where a zone starts or ends.
  [[nodiscard]] base::quantity::ImageTileIndex CutAfter(
      base::quantity::ImageTileIndex first) const {
    if (IsDone()) {
      return kPastEvery;
    }
    return Zone().first > first ? Zone().first : Zone().end;
  }

  // The passes of the image tile `tile`; none when no zone holds it.
  [[nodiscard]] PassRanges At(base::quantity::ImageTileIndex tile) const {
    return !IsDone() && Zone().first <= tile && tile < Zone().end
               ? zones_.subspan(at_).front().ranges
               : PassRanges();
  }

  // Goes past the zones that end at or before `from`.
  void Skip(base::quantity::ImageTileIndex from) {
    while (!IsDone() && Zone().end <= from) {
      ++at_;
    }
  }

 private:
  // The zone not yet gone past. The cursor is not done.
  [[nodiscard]] product::Zone Zone() const {
    return zones_.subspan(at_).front().zone;
  }

  std::span<const ZoneRanges> zones_;
  std::size_t at_ = 0;
};

}  // namespace

template <typename Combine>
ZonePasses Overlay(const ZonePasses& left, const ZonePasses& right,
                   const Combine& combine) {
  ZonePasses result;
  Cursor one(left.zones());
  Cursor other(right.zones());
  // The first image tile not yet laid.
  base::quantity::ImageTileIndex from;
  while (!one.IsDone() || !other.IsDone()) {
    const base::quantity::ImageTileIndex first =
        std::min(one.StartFrom(from), other.StartFrom(from));
    const base::quantity::ImageTileIndex end =
        std::min(one.CutAfter(first), other.CutAfter(first));
    result.Append({.first = first, .end = end},
                  combine(one.At(first), other.At(first)));
    from = end;
    one.Skip(from);
    other.Skip(from);
  }
  return result;
}

ZonePasses::ZonePasses(product::Zone zone, const PassRanges& ranges) {
  Append(zone, ranges);
}

void ZonePasses::Append(product::Zone zone, const PassRanges& ranges) {
  if (zone.IsEmpty() || ranges.ranges().empty()) {
    return;
  }
  UMBRA_ASSERT(zones_.empty() || zones_.back().zone.end <= zone.first,
               "the pieces of an overlay come in order, apart");
  if (!zones_.empty() && zones_.back().zone.end == zone.first &&
      zones_.back().ranges == ranges) {
    zones_.back().zone.end = zone.end;
    return;
  }
  zones_.push_back({.zone = zone, .ranges = ranges});
}

void ZonePasses::Add(product::Zone zone, const PassRanges& ranges) {
  Add(ZonePasses(zone, ranges));
}

void ZonePasses::Add(const ZonePasses& other) {
  if (other.IsEmpty()) {
    return;
  }
  *this = Overlay(*this, other,
                  [](const PassRanges& held, const PassRanges& added) {
                    PassRanges both = held;
                    both.Add(added);
                    return both;
                  });
}

PassRanges ZonePasses::In(product::Zone zone) const {
  if (zone.IsEmpty()) {
    return {};
  }
  base::quantity::ImageTileIndex covered = zone.first;
  std::optional<PassRanges> common;
  for (const ZoneRanges& held : zones_) {
    if (!product::IsOverlapping(held.zone, zone)) {
      continue;
    }
    if (held.zone.first > covered) {
      return {};
    }
    covered = std::max(covered, held.zone.end);
    common = common.has_value() ? Common(*common, held.ranges) : held.ranges;
  }
  return covered < zone.end ? PassRanges() : common.value_or(PassRanges());
}

ZonePasses Without(const ZonePasses& from, const ZonePasses& removed) {
  return Overlay(from, removed,
                 [](const PassRanges& held, const PassRanges& taken) {
                   return Without(held, taken);
                 });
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
  return Without(part, whole).IsEmpty();
}

base::quantity::ImageTilePassTotal ImageTilePasses(const ZonePasses& set) {
  base::quantity::ImageTilePassTotal total;
  for (const ZoneRanges& held : set.zones()) {
    total += base::quantity::ImageTilePassTotal(
        static_cast<std::uint64_t>(held.ranges.passes().Value()) *
        held.zone.size().Value());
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
