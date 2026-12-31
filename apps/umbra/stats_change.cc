// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a figure of two runs is written. What the text looks like is in
// apps/umbra/stats_change.h.
//
// Each function writes both values in the units of a report, then the change
// between them. Change rounds to a whole percentage, and writes the sign
// itself.

#include "stats_change.h"

#include <cmath>
#include <format>
#include <string>
#include <string_view>

#include "stats_fields.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.

namespace umbra::stats {

std::string Change(double now, double was) {
  if (was == 0.0) {
    return {};
  }
  // A change is signed, and may be several times the old value. So it is
  // no share of a whole, and it is written here.
  const double hundredths =
      std::round(base::quantity::kHundredths * (now - was) / was);
  if (hundredths > 0.0) {
    return std::format("+{:.0f}%", hundredths);
  }
  return hundredths < 0.0 ? std::format("−{:.0f}%", -hundredths) : "0%";
}

std::string Was(std::string_view now, std::string_view was,
                std::string_view change) {
  return change.empty() || now == was
             ? std::format("{} (was {})", now, was)
             : std::format("{} (was {}, {})", now, was, change);
}

std::string DurationsCompared(Seconds now, Seconds was) {
  // The change is a ratio of the two times, whatever their unit.
  return Was(Duration(now), Duration(was), Change(now.count(), was.count()));
}

std::string WaitsCompared(const Lines& lines, const Wait& now,
                          const Wait& was) {
  const std::string now_text = Duration(now.time);
  const std::string was_text = Duration(was.time);
  // Was compares the two texts to leave out a change that does not show. The
  // marks would make equal texts differ, so that is decided here.
  return Was(lines.Mark(now_text, now.attention),
             lines.Mark(was_text, was.attention),
             now_text == was_text ? std::string()
                                  : Change(now.time.count(), was.time.count()));
}

std::string SizesCompared(base::quantity::Bytes now,
                          base::quantity::Bytes was) {
  return Was(std::format("{}", now), std::format("{}", was),
             Change(static_cast<double>(now.Value()),
                    static_cast<double>(was.Value())));
}

}  // namespace umbra::stats
