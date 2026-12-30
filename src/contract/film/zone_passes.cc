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
// within a piece each set holds one count, 0 where it has no zone:
//
//   left     0 ───────────── 8
//   right          4 ───────────── 12
//   pieces   0 ─── 4 ─────── 8 ─── 12
//
// Each piece gets what the function makes of the two, and the pieces are
// appended in order, so neighbours that hold as many passes join.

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
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::film {
namespace {

// The image tile past every zone: the end of a set's last piece.
constexpr base::quantity::ImageTileIndex kPastEvery(
    std::numeric_limits<std::uint32_t>::max());

// The most passes of one image tile that their count holds.
constexpr base::quantity::PassCount kMostPasses(
    std::numeric_limits<base::quantity::PassCount::Rep>::max());

// Whether the passes of `added` fit with those that `set` holds in the same
// image tiles: no image tile's sum is more than kMostPasses.
//
// The passes of an image tile add where a zone of `set` shares it with
// `added`. Each zone holds as many passes in all its image tiles, so each
// zone of `set` that overlaps `added` is one sum to ask about. The question
// subtracts, and adds nothing, so nothing wraps.
bool CanAdd(const ZonePasses& set, const ZoneCount& added) {
  return std::ranges::none_of(set.zones(), [&added](const ZoneCount& held) {
    return product::IsOverlapping(held.zone, added.zone) &&
           added.passes > kMostPasses - held.passes;
  });
}

// Where an overlay stands in the zones of one set: the zone it has not yet
// gone past, if any.
class Cursor {
 public:
  explicit Cursor(
      std::span<const ZoneCount> zones UMBRA_LIFETIME_CAPTURE_BY_THIS)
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

  // The passes of the image tile `tile`; 0 when no zone holds it.
  [[nodiscard]] base::quantity::PassCount At(
      base::quantity::ImageTileIndex tile) const {
    return !IsDone() && Zone().first <= tile && tile < Zone().end
               ? zones_.subspan(at_).front().passes
               : base::quantity::PassCount();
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

  std::span<const ZoneCount> zones_;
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

ZonePasses::ZonePasses(product::Zone zone, base::quantity::PassCount passes) {
  Append(zone, passes);
}

void ZonePasses::Append(product::Zone zone, base::quantity::PassCount passes) {
  if (zone.IsEmpty() || passes == base::quantity::PassCount()) {
    return;
  }
  UMBRA_ASSERT(zones_.empty() || zones_.back().zone.end <= zone.first,
               "the pieces of an overlay come in order, apart");
  if (!zones_.empty() && zones_.back().zone.end == zone.first &&
      zones_.back().passes == passes) {
    zones_.back().zone.end = zone.end;
    return;
  }
  zones_.push_back({.zone = zone, .passes = passes});
}

void ZonePasses::Add(product::Zone zone, base::quantity::PassCount passes) {
  Add(ZonePasses(zone, passes));
}

void ZonePasses::Add(const ZonePasses& other) {
  if (other.IsEmpty()) {
    return;
  }
  *this = Overlay(*this, other,
                  [](base::quantity::PassCount held,
                     base::quantity::PassCount added) { return held + added; });
}

base::quantity::PassCount ZonePasses::In(product::Zone zone) const {
  if (zone.IsEmpty()) {
    return {};
  }
  // The zones are sorted and apart, so they cover `zone` when each starts
  // where the one before ended, from the zone's first image tile on.
  base::quantity::ImageTileIndex covered = zone.first;
  std::optional<base::quantity::PassCount> least;
  for (const ZoneCount& held : zones_) {
    if (!product::IsOverlapping(held.zone, zone)) {
      continue;
    }
    if (held.zone.first > covered) {
      return {};
    }
    covered = std::max(covered, held.zone.end);
    least = std::min(least.value_or(held.passes), held.passes);
  }
  return covered < zone.end ? base::quantity::PassCount()
                            : least.value_or(base::quantity::PassCount());
}

std::optional<ZonePasses> Sum(const ZonePasses& one, const ZonePasses& other) {
  for (const ZoneCount& added : other.zones()) {
    if (!CanAdd(one, added)) {
      return std::nullopt;
    }
  }
  // Every image tile's passes fit, so Add wraps nothing.
  ZonePasses sum = one;
  sum.Add(other);
  return sum;
}

ZonePasses Without(const ZonePasses& from, const ZonePasses& removed) {
  return Overlay(
      from, removed,
      [](base::quantity::PassCount held, base::quantity::PassCount taken) {
        return held > taken ? held - taken : base::quantity::PassCount();
      });
}

ZonePasses OutsideOf(const ZonePasses& set, const ZonePasses& other) {
  return Overlay(
      set, other,
      [](base::quantity::PassCount held, base::quantity::PassCount there) {
        return there == base::quantity::PassCount()
                   ? held
                   : base::quantity::PassCount();
      });
}

bool Contains(const ZonePasses& whole, const ZonePasses& part) {
  return Without(part, whole).IsEmpty();
}

base::quantity::ImageTilePassTotal ImageTilePasses(const ZonePasses& set) {
  base::quantity::ImageTilePassTotal total;
  for (const ZoneCount& held : set.zones()) {
    total += base::quantity::ImageTilePassTotal(
        static_cast<std::uint64_t>(held.passes.Value()) *
        held.zone.size().Value());
  }
  return total;
}

}  // namespace umbra::contract::film
