// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The share by rate: how much of the work left each of several takers takes
// next, so that the faster takes more and the slower takes less. This file
// owns the share by rate, what a taker and its rate are, and what the tail of
// a product is.
//
// The problem. Several takers render one piece of work together. Each takes a
// part of it, renders that part, and comes back for more. umbra has takers at
// two levels:
//
// - the render nodes of a run, which take zones of a product frame from the
//   coordinator node (src/coordinator/run/frame_passes.h);
// - the devices of a render node, which take smaller zones from the zones that
//   their render node holds (include/umbra/contract/pass/zone_size.h).
//
// Some takers are faster than others. The work ends with its last image tile.
// The time at the end in which takers without work wait for the last zones is
// the tail of the product.
//
// The work is counted in passes of image tiles: an image tile through 64
// passes is 64 of them. A taker's rate is the work that it renders per second.
// For example, 220 passes of image tiles are left, and two takers share them.
// The slow one renders 100 of them per second, and the fast one 1000. If each
// took an equal part, 110, the fast one would end after 0.11 s, and the slow
// one after 1.1 s. The fast one would wait for about a second: the tail is as
// long as the slowest taker needs.
//
// The solution. A taker takes a part of the work left that is as large as its
// rate among the rates of all the takers. While the slow one renders 1, the
// fast one renders 10. So the slow one's part is 1 of every 11, which is 20,
// and the fast one's is 10 of every 11, which is 200. Each renders its part in
// 0.2 s, and they end together. Each column is 100 ms here, and a dot is a
// taker that waits:
//
//   equal parts:               parts by rate:
//     slow  ███████████          slow  ██
//     fast  █··········          fast  ██
//
// Half of the part. A rate is a guess. It is measured on the image tiles
// before, and an image tile of sky renders faster than one of foliage. A taker
// that took its whole part by a rate that was too high would end after the
// others. So a taker takes half of its part, and comes back for more. Of the
// 220 above, the fast taker takes 100, and the slow one 10. Each time a taker
// comes back, less is left, so its share is smaller. A wrong guess near the
// end is then a wrong guess about little work.
//
// The least share. Two takers never split an image tile. So a share is at
// least one pass of an image tile, and whoever cuts a zone by it cuts at least
// one image tile (ZoneLimit::Of, PassLedger::TakeZone). A taker that asks gets
// that least share even when no work is left as it asks. The last image tile
// of the work goes to the taker that asks for it, even the slowest.
//
// The tail that is left. As far as the rates are right, the takers end
// together, but for that last image tile. The tail is then at most the time by
// which the slowest taker ends one image tile after the fastest. A rate that
// is wrong makes a taker end its zone later than the share says, and the tail
// longer by as much.
//
// Without rates. A taker has no rate until it has rendered something. Until
// every taker has a rate, nobody knows the parts. Each taker then takes an
// equal part, halved: one part in 2N of the work left, for N takers.
//
// A taker alone takes all the work: nobody waits for it.
//
// With L the work left, r the taker's rate, R the rates of the other takers
// added up, and N the takers:
//
//   share = ⌈L·r / (2·(r + R))⌉    once every taker has a rate
//   share = ⌈L / (2·N)⌉            until then
//
// Where the share comes from. Guided self-scheduling gives each of N
// processors 1/N of the work left. Factoring gives them half of that, so that
// the first to take, which may be slow, does not end last. umbra takes
// factoring's half, and weighs each taker's part by its rate once the takers
// have rates.
//
// Sources:
// - Constantine D. Polychronopoulos and David J. Kuck, "Guided Self-Scheduling:
//   A Practical Scheduling Scheme for Parallel Supercomputers", IEEE
//   Transactions on Computers C-36(12), 1987, doi:10.1109/TC.1987.5009495; the
//   share of 1/N of what is left.
// - Susan Flynn Hummel, Edith Schonberg and Lawrence E. Flynn, "Factoring: A
//   Method for Scheduling Parallel Loops", Communications of the ACM 35(8),
//   1992, doi:10.1145/135226.135232; half of that share.

#pragma once

#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// All the work there is: no limit of work. It is the share of a taker alone.
inline constexpr base::quantity::ImageTilePassTotal kAllWork(
    std::numeric_limits<std::uint64_t>::max());

// Passes of image tiles per second are the unit of a taker's rate.
struct ImageTilePassPerSecond {
  static constexpr base::quantity::UnitScaling kScaling =
      base::quantity::UnitScaling::kSi;
  static constexpr std::string_view kSymbol = "image tile passes/s";
};

// A taker's rate: the passes of image tiles that it renders per second, above
// zero. A taker that has measured nothing yet has no rate, which an empty
// std::optional<WorkRate> says.
using WorkRate = base::quantity::Quantity<ImageTilePassPerSecond, double>;

// Is the tag of the takers of some work: the devices of a render node, or the
// render nodes of a run.
struct TakerTag {
  using Rep = std::uint32_t;
};

// How many takers there are.
using TakerCount = base::quantity::Count<TakerTag>;

// What a taker knows of the other takers when it asks for its share.
struct OtherTakers {
  // The other takers.
  TakerCount count;
  // Those of them that have a rate.
  TakerCount rated;
  // The rates of those, added up.
  WorkRate rate_together;
};

// The rate of a taker that renders a pass of an image tile in `pass_time`.
// None for a taker with no time, and for a time of zero or less, which gives
// no rate.
[[nodiscard]] std::optional<WorkRate> RateOf(
    std::optional<std::chrono::duration<double>> pass_time);

// The work that a taker of `rate` renders in `time`, rounded as a share is,
// and at least one pass of an image tile.
[[nodiscard]] base::quantity::ImageTilePassTotal WorkIn(
    WorkRate rate, std::chrono::duration<double> time);

// The share by rate of the work `left` for a taker of `rate` beside `others`,
// as the file description says: half of the taker's part by the rates, or one
// part in 2N until the taker and every other have a rate. `rate` is none for a
// taker that has no rate yet. The share is at least one pass of an image tile,
// from which a zone of at least one image tile is cut, and kAllWork for a
// taker alone.
[[nodiscard]] base::quantity::ImageTilePassTotal ShareByRate(
    base::quantity::ImageTilePassTotal left, std::optional<WorkRate> rate,
    const OtherTakers& others);

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
