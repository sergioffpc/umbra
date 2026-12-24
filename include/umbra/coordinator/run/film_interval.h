// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The film interval T: how often a render node sends a partial film. This file
// owns T, and how the coordinator node chooses it for each render node
// (docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md).
//
// A partial film is what a render node has rendered since its last one
// (include/umbra/network/service/render_node.h). T also sets the size of the
// blocks of passes. Each block keeps the render node busy for about T
// (include/umbra/coordinator/run/coordinator_node.h).
//
// The problem. A short T is good for the user. The display, the checkpoint and
// the end of a frame then follow close behind the render. But each film costs
// the coordinator node time. One thread receives the messages of every render
// node, and folds the films into the image. While it is busy with films, the
// requests of the others wait. With many render nodes or large films, a short T
// would keep it busy with nothing else. No user can know the right T. It
// depends on the network, on the size of the films and on the number of render
// nodes.
//
// The solution. The coordinator node measures what the films cost it. Then it
// takes the shortest T with which the films of all render nodes take at most a
// tenth of its time.
//
// The cost of a film. It is the time from the moment the coordinator node lets
// the render node send the film (kFilmSend) until the film is folded whole. So
// it counts both the network and the folding. A film may first wait for its
// turn, behind another film of its product. That wait does not count, since the
// coordinator node serves others meanwhile.
//
// Smoothing. One film may be slow by chance, when the network is busy for a
// moment. T should not jump for that. So the coordinator node keeps a smoothed
// cost, and each new film moves it only a quarter of the way toward its own
// cost. Say that the smoothed cost is 0.3 s, and a film takes 0.7 s. The
// smoothed cost becomes 0.3 + (0.7 − 0.3)/4 = 0.4 s. If the next films take 0.3
// s again, it goes back a quarter of the way each time. This is called an
// exponential moving average. With c the cost of the new film, ĉ the smoothed
// cost and α = 1/4 (kFilmCostWeight):
//
//   ĉ ← ĉ + α·(c − ĉ)
//
// The first film sets ĉ = c. Each product has a smoothed cost of its own, since
// their films differ in size. A render node sends one film of each product that
// it renders every T. So the cost C of a render node per T is the sum of the ĉ
// of its products.
//
// The rule. Take 4 render nodes, whose films cost 0.3 s each. In every T, the
// films take 4 × 0.3 = 1.2 s of the coordinator node's time. For that to be a
// tenth, T must be 12 s. With N render nodes and the share f = 1/10
// (kFilmBudget):
//
//   T = N·C / f
//
// kept from 1 s to 60 s. Films that cost a few milliseconds give the shortest
// T, 1 s.
//
// - Less than 1 s would gain the user nothing worth the films.
// - With more than 60 s, the display, the checkpoint and the end of a frame
//   would fall too far behind.
//
// So 60 s holds even when the films then take more than a tenth of the time.
// The run ends with a hint that says so, film-interval
// (include/umbra/contract/metric/hints.h). For a run of several frames, it
// advises a render farm, which gives the frames to separate runs. For a run of
// one frame, it advises fewer render nodes.
//
// Each render node counts its own C, N times, as if all the others were like
// it. So one with a slow network gets a long T, and makes nobody else's longer.
//
// When T changes. A render node starts at 1 s, since it has sent no film to
// measure. Its first film folded sets its T. The coordinator node chooses T
// again when:
//
// - a later film changes the cost of the render node;
// - a render node joins or leaves the run, which changes N for all of them.
//
// Each block carries the T that it was sized with. The render node goes by the
// T of the last block that it got (include/umbra/network/protocol/protocol.h).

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
// nodes may take, a tenth.
inline constexpr base::quantity::Fraction kFilmBudget(0.1F);

// The shortest T, 1 s. Every render node starts at this T.
inline constexpr std::chrono::duration<double> kShortestFilmInterval =
    network::protocol::kFirstFilmInterval;
// The longest T, 60 s. It holds even when the films then take more than f.
inline constexpr std::chrono::duration<double> kLongestFilmInterval{60.0};

// α: how much of the way each new film moves the smoothed cost, from 0 to 1.
// With 1/4, each film that follows leaves an older one 3/4 of its weight. A
// film four films back weighs about a third of the newest: 0.75⁴ ≈ 0.32.
inline constexpr double kFilmCostWeight = 0.25;

// A render node's T, with the values it was chosen from.
struct FilmInterval {
  // T, from 1 s to 60 s.
  std::chrono::duration<double> interval{kShortestFilmInterval};
  // N·C/f, before it is kept within the bounds. It is 0 before the render
  // node's first film.
  std::chrono::duration<double> wanted{0.0};
  // C: what the render node's films cost per T.
  std::chrono::duration<double> cost{0.0};
  // N: the render nodes in the run.
  base::quantity::RenderNodeCount render_nodes;

  // Whether the rule asks for more than the longest T. The films then take more
  // than f of the coordinator node's time.
  [[nodiscard]] bool IsHeld() const { return wanted > kLongestFilmInterval; }

  friend bool operator==(const FilmInterval&, const FilmInterval&) = default;
};

// The T of a render node whose films cost `cost` per T, among `render_nodes`
// render nodes, itself included.
[[nodiscard]] FilmInterval FilmIntervalOf(
    std::chrono::duration<double> cost,
    base::quantity::RenderNodeCount render_nodes);

// One render node's film costs, smoothed per product.
class FilmCosts {
 public:
  // Counts a film of the product of index `product`, which cost `cost`.
  void Add(base::quantity::ProductIndex product,
           std::chrono::duration<double> cost);

  // C: the sum of the smoothed costs of the products. None before the render
  // node's first film.
  [[nodiscard]] std::optional<std::chrono::duration<double>> PerInterval()
      const;

 private:
  // ĉ, in seconds, of each product the render node has sent a film of, by
  // the product's index.
  std::map<base::quantity::ProductIndex, double> smoothed_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
