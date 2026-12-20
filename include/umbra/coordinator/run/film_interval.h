// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node chooses each render node's film interval T. This
// file owns the rule
// (docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md).
//
// What T does. A render node sends a partial film of each product frame it
// renders about once every T (include/umbra/network/service/render_node.h). The
// coordinator node sizes the render node's blocks to keep it busy for about T
// (include/umbra/coordinator/run/coordinator_node.h). A short T keeps the
// display, the checkpoint and the end of a frame close behind the render.
//
// But each film costs the coordinator node time. One coordinator node thread
// receives every render node's messages, the films' chunks among them. That
// thread also folds each chunk into the product film, one film at a time per
// product (include/umbra/contract/film/product_film.h). Meanwhile, the other
// render nodes' requests and films wait. So T is the shortest interval that
// keeps the films within a fixed share of the coordinator node's time.
//
// Film cost. A film's cost c is the film's time on the coordinator node, by the
// coordinator node's clock. It runs from the film's grant (kFilmSend) until the
// film is folded whole. It covers receiving the film,
// over the network or the loopback, and folding it. It leaves out the time a
// film waits for its grant behind another film of its product. The
// coordinator node serves other render nodes during that wait.
//
// An exponential moving average smooths each render node's cost on each
// product. Then one film slowed by a burst of traffic moves T little:
//
//   ĉ ← ĉ + α·(c − ĉ),   α = kFilmCostWeight
//
// The first film sets ĉ = c. A render node sends one film of each product it
// renders every T. So its cost per T, in seconds, is the sum over those
// products:
//
//   C = Σ ĉ
//
// The rule. N render nodes, each sending films of cost C every T, take
// N·C/T of the coordinator node's time. That share must stay within the budget
// f = kFilmBudget. The shortest T within budget is
//
//   N·C / T ≤ f   ⇒   T = N·C / f
//
// clamped to [kShortestFilmInterval, kLongestFilmInterval]. For example,
// take 4 render nodes whose films cost 0.3 s each. Then
// T = 4 × 0.3 s / 0.1 = 12 s. A render node whose films cost a few
// milliseconds stays at 1 s.
//
// The bounds hold for these reasons:
//
// - Below 1 s, the display and the checkpoint gain nothing worth the films.
// - Above 60 s, the end of a frame, the display and the checkpoint fall too
//   far behind the render.
//
// So the 60 s maximum prevails over the budget. The films then take more
// than f, and the run ends with the film-interval hint
// (include/umbra/contract/metric/hints.h). The hint's remedy is a render farm
// for a run of several frames, and fewer render nodes for a run of one.
//
// The rule charges every render node its own C times N, rather than the sum
// of the others' costs. Each render node pays its share as if all sent
// films alike.
//
// When T changes. A render node starts at kShortestFilmInterval, the T of
// its first block (network::protocol::kFirstFilmInterval). It has sent no film
// to measure yet. Its first folded film sets its T. The coordinator node
// chooses T again in two cases:
//
// - a later film changes the render node's cost;
// - a render node joins or leaves the run, which changes N for every render
//   node.
//
// Each block carries the T the coordinator node sized it with. The render node
// schedules its films by the T of the last block it received
// (include/umbra/network/protocol/protocol.h).

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/network/protocol/protocol.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// f: the share of the coordinator node's time that the films of all render
// nodes may take.
inline constexpr base::quantity::Fraction kFilmBudget(0.1F);

// The shortest T, 1 s. Every render node starts at this T.
inline constexpr std::chrono::duration<double> kShortestFilmInterval =
    network::protocol::kFirstFilmInterval;
// The longest T, 60 s. It prevails over the budget.
inline constexpr std::chrono::duration<double> kLongestFilmInterval{60.0};

// α: the weight of a render node's newest film in its smoothed film cost,
// from 0 to 1. The weight of older films falls by 1 − α a film. A film four
// films back weighs about a third of the newest: 0.75⁴ ≈ 0.32.
inline constexpr double kFilmCostWeight = 0.25;

// A render node's T as the rule chose it, with the values it chose it from.
struct FilmInterval {
  // T: the interval the budget asks for, clamped to the bounds.
  std::chrono::duration<double> interval{kShortestFilmInterval};
  // N·C/f: the T the budget asks for, before the clamp. It is 0 before the
  // render node's first film.
  std::chrono::duration<double> wanted{0.0};
  // C: the render node's film cost per T. It is the sum of the render
  // node's smoothed costs over its products.
  std::chrono::duration<double> cost{0.0};
  // N: the render nodes in the run.
  base::quantity::RenderNodeCount render_nodes;

  // Whether the longest T prevails over the budget. Then the films take
  // more than f of the coordinator node's time.
  [[nodiscard]] bool IsHeld() const { return wanted > kLongestFilmInterval; }

  friend bool operator==(const FilmInterval&, const FilmInterval&) = default;
};

// The T of a render node among `render_nodes` render nodes, N. Its film cost
// per T is `cost`, C. T is N·C/f, clamped to the bounds.
[[nodiscard]] FilmInterval FilmIntervalOf(
    std::chrono::duration<double> cost,
    base::quantity::RenderNodeCount render_nodes);

// One render node's film costs, smoothed per product.
class FilmCosts {
 public:
  // Adds a film's cost into the smoothed cost of the product of index
  // `product`. The film took `cost` from its grant to its fold.
  void Add(base::quantity::ProductIndex product,
           std::chrono::duration<double> cost);

  // C: the sum of the smoothed costs over the render node's products. None
  // before the render node's first film.
  [[nodiscard]] std::optional<std::chrono::duration<double>> PerInterval()
      const;

 private:
  // ĉ, in seconds, of each product the render node has sent a film of, by
  // the product's index.
  std::map<base::quantity::ProductIndex, double> smoothed_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
