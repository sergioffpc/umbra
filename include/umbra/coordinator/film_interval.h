// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator of a distributed render chooses each render node's
// film interval T: the owner of the rule
// (docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md).
//
// What T does. A render node sends a partial film of each product frame it
// renders about once every T (include/umbra/remote/render_node.h), and the
// coordinator sizes its blocks to keep it busy about T
// (include/umbra/coordinator/coordinator.h). A short T keeps the display,
// the checkpoint and a frame's tail close behind the render. But each film
// costs the coordinator: one thread of it receives every render node's
// messages, the films' chunks among them, and folds each chunk into the
// product's film (include/umbra/coordinator/film_fold.h), one film at a
// time per product. While it does, the other render nodes' requests and
// films wait. So T is the shortest that keeps the films within a fixed
// share of the coordinator's time.
//
// Film cost. A film's cost c is its time on the coordinator: from the
// grant that lets it go (kFilmSend) until it is folded whole, on the
// coordinator's clock. It is the time of receiving it, over the network or
// the loopback, and of folding it; the time a film waits for its grant,
// behind another of its product, does not count, since the coordinator
// serves others meanwhile. Each render node's cost on each product is
// smoothed by an exponential moving average, so that one film slowed by a
// passing burst on the link moves T little:
//
//   ĉ ← ĉ + α·(c − ĉ),   α = kFilmCostWeight
//
// the first film setting ĉ = c. A render node sends one film of each
// product it renders every T, so its cost per T is C = Σ ĉ over those
// products, in seconds.
//
// The rule. N render nodes, each sending films of cost C every T, take
// N·C/T of the coordinator's time. Within the budget f = kFilmBudget:
//
//   N·C / T ≤ f   ⇒   T = N·C / f
//
// the shortest T within budget, clamped to [kShortestFilmInterval,
// kLongestFilmInterval]. Below 1 s the display and the checkpoint gain
// nothing worth the films. Above 60 s a frame's tail, the display and the
// checkpoint fall too far behind the render, so the 60 s maximum prevails
// over the budget: the films then take more than f, and the run ends with
// the film-interval hint (include/umbra/render/hints.h), whose remedy is
// fewer render nodes per coordinator. A render node of 0.3 s films among 4
// takes T = 4 × 0.3 s / 0.1 = 12 s; one of a few milliseconds stays at
// 1 s. The rule takes every render node's C as its own, rather than
// summing the others': each is charged its share as if all sent alike.
//
// When. A render node starts at kShortestFilmInterval, the T of its first
// block (remote::kFirstFilmInterval): it has sent no film to measure yet.
// Its first film folded sets its T; T is chosen again as each later film
// changes its cost, and for every render node as one joins or leaves the
// run, which changes N. Each block carries the T its size was computed
// with, and the render node schedules its films by the T of the last block
// it received (include/umbra/remote/protocol.h).

#ifndef UMBRA_COORDINATOR_FILM_INTERVAL_H_
#define UMBRA_COORDINATOR_FILM_INTERVAL_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>

#include "umbra/core/safety.h"
#include "umbra/remote/protocol.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// f: the share of the coordinator's time the films of every render node
// may take, from 0 to 1.
inline constexpr double kFilmBudget = 0.1;

// The bounds of T. The shortest is every render node's first.
inline constexpr std::chrono::duration<double> kShortestFilmInterval =
    remote::kFirstFilmInterval;
inline constexpr std::chrono::duration<double> kLongestFilmInterval{60.0};

// α: the weight of a render node's newest film in its smoothed film cost,
// from 0 to 1; its film of four films before weighs about a third of it.
inline constexpr double kFilmCostWeight = 0.25;

// A render node's T as the rule chose it, with what it was chosen from.
struct FilmInterval {
  // T: the budget's, clamped to the bounds.
  std::chrono::duration<double> interval{kShortestFilmInterval};
  // N·C/f: the T the budget asks for, before the clamp; 0 before the
  // render node's first film.
  std::chrono::duration<double> wanted{0.0};
  // C: the render node's film cost per T, its smoothed costs summed over
  // its products.
  std::chrono::duration<double> cost{0.0};
  // N: the render nodes in the run.
  std::size_t render_nodes = 0;

  // Whether the longest T prevailed over the budget: the films take more
  // than f of the coordinator's time.
  [[nodiscard]] bool IsHeld() const { return wanted > kLongestFilmInterval; }

  friend bool operator==(const FilmInterval&, const FilmInterval&) = default;
};

// The T of a render node whose film cost per T is `cost`, C, among
// `render_nodes` render nodes, N: N·C/f clamped to the bounds.
[[nodiscard]] FilmInterval FilmIntervalOf(std::chrono::duration<double> cost,
                                          std::size_t render_nodes);

// One render node's film costs, smoothed per product.
class FilmCosts {
 public:
  // Adds the cost of a film of the product of index `product` that took
  // `cost`, from its grant to its fold, into the product's smoothed cost.
  void Add(std::uint32_t product, std::chrono::duration<double> cost);

  // C: its smoothed costs summed over its products; none before its first
  // film.
  [[nodiscard]] std::optional<std::chrono::duration<double>> PerInterval()
      const;

 private:
  // ĉ of each product it sent a film of, by the product's index, in
  // seconds.
  std::map<std::uint32_t, double> smoothed_;
};

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_COORDINATOR_FILM_INTERVAL_H_
