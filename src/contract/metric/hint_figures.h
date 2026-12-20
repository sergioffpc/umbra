// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What every rule of include/umbra/contract/metric/hints.h shares: the
// shortest phase worth a hint, the share of one time in another, and the
// figures a hint reads, as the report keys them. hints.cc holds the rules of
// a machine, its network and its frame. device_hints.cc holds the rules of
// one device.

#pragma once

#include <cstdint>
#include <string>
#include <utility>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/metric/hints.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::metric {

// The shortest phase that a hint is given for. A shorter phase is not worth
// a change of the system.
inline constexpr PhaseTime kShortestPhase{1.0};

// Returns the share of `whole` that `part` took.
[[nodiscard]] inline base::quantity::Fraction ShareOf(PhaseTime part,
                                                      PhaseTime whole) {
  return base::quantity::ShareOf(part.count(), whole.count());
}

// Returns `count` as a figure named `name`.
[[nodiscard]] inline HintFigure CountFigure(std::string name,
                                            std::uint64_t count) {
  return {.name = std::move(name), .value = static_cast<double>(count)};
}

// Returns `count` as a figure named `name`, whatever it counts.
template <base::quantity::Numbered Tag>
[[nodiscard]] HintFigure CountFigure(std::string name,
                                     base::quantity::Count<Tag> count) {
  return CountFigure(std::move(name), std::uint64_t{count.Value()});
}

// Returns `size` as a figure named `name`, in bytes.
[[nodiscard]] inline HintFigure BytesFigure(std::string name,
                                            base::quantity::Bytes size) {
  return CountFigure(std::move(name), size.Value());
}

// Returns `time` as a figure named `name`, in seconds.
[[nodiscard]] inline HintFigure SecondsFigure(std::string name,
                                              PhaseTime time) {
  return {.name = std::move(name), .value = time.count()};
}

}  // namespace umbra::contract::metric

UMBRA_ASSUME_NONNULL_END
