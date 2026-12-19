// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the coordinator node measures of each render node over one frame. The
// measures serve two ends:
// - they size the render node's blocks, and choose its film interval T
//   (include/umbra/coordinator/run/film_interval.h);
// - they make the render node's entry in the frame's report
//   (RenderNodeFrame, include/umbra/coordinator/run/frame_report.h).
//
// The coordinator node measures four things of each render node:
// - its rate on each product, from its films folded whole;
// - the cost of its films to the coordinator node, from which T is chosen;
// - what crossed its connection;
// - the time each of its devices ran slowed down, from its heartbeats.
//
// A render node's measures run from the frame's start, or from its join,
// until it goes or the frame ends. frame_run.h runs the frame's rounds, and
// frame_passes.h its passes.

#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "members.h"
#include "product_frame_state.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/identity.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/coordinator/run/film_interval.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/transport/connection.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// The rate of each render node on each product, in passes per second. The
// key is the render node's id and the product's index in the order of the
// render settings. Rates carry from frame to frame. So a product frame
// starts from the rate of the same product in the frame before.
using Rates = std::map<
    std::pair<base::quantity::RenderNodeId, base::quantity::ProductIndex>,
    double>;

// What sizes the render nodes' blocks: their rates, and the clock that
// times their films. Each render node has its own T (Member).
struct Pace {
  // Carried from frame to frame.
  Rates rates;
  // The coordinator node's clock. Outlives the run.
  const network::protocol::Clock* clock;
};

// Whether a render node that is gone from the run was lost, or left.
enum class Loss : std::uint8_t { kLost, kLeft };

// What the coordinator node measures of each render node over one frame.
class FrameMeasures {
 public:
  // The measures of frame `frame` of the render nodes of `members`. `pace`
  // times them and keeps their rates. Both outlive the object.
  FrameMeasures(base::quantity::FrameIndex frame,
                Members& members UMBRA_LIFETIME_CAPTURE_BY_THIS,
                Pace& pace UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : frame_(frame), members_(&members), pace_(&pace) {}

  // Whether the coordinator node still takes a render node's measures of the
  // frame.
  enum class Open : std::uint8_t { kNo, kYes };

  // What the coordinator node measures of one render node over the frame.
  struct Taking {
    // The connection's received bytes and link figures when the frame
    // started for the render node.
    base::quantity::Bytes received{0};
    std::optional<network::transport::LinkFigures> link;
    // The measures so far, and the passes and the time that the rate is
    // measured over.
    NodeMeasures measures;
    base::quantity::PassTotal rated_passes;
    std::chrono::duration<double> rated{};
    // The T of each block handed to the render node, summed, and the number
    // of those blocks. Then the costs of its films folded and of their
    // folds, summed, and the number of those films.
    std::chrono::duration<double> intervals{};
    std::uint64_t blocks = 0;
    std::chrono::duration<double> film_costs{};
    std::chrono::duration<double> fold_costs{};
    std::uint64_t films_timed = 0;
    // When the render node's heartbeat before was heard, or when its
    // measures started.
    std::chrono::steady_clock::time_point heard;
    // Whether the render node is still measured. Once it is gone: whether
    // it was lost or left, and why.
    Open open = Open::kYes;
    Loss loss = Loss::kLost;
    std::string gone;
  };

  // Starts measuring each render node in the run over the frame.
  void StartTakingLive();

  // Starts measuring `member` over the frame, unless the measures have
  // started already.
  void StartTaking(const Member& member);

  // Stops measuring `member`, whose measures are `taking`. Records what
  // crossed its connection since the frame started for it.
  static void StopTaking(const Member& member, Taking& taking);

  // The number of devices of `member` that fit the frame, as its
  // kCommitted said. None when `member` has not committed the frame.
  [[nodiscard]] std::optional<std::uint32_t> FitOf(const Member& member) const;

  // The measures of `member` over the frame. Starts them if they have not
  // started.
  [[nodiscard]] Taking& TakingOf(const Member& member);

  // Counts `interval`, the T of a block handed out, into `taking`. The T
  // adds to the render node's mean T. A held T counts too, as NoteHeld
  // says.
  static void CountInterval(Taking& taking, const FilmInterval& interval);

  // Measures `member`'s rate on `product_frame`'s product from the film that
  // has just folded whole, which holds the passes of `film.arriving`. The rate
  // is those passes over the time since the render node's last film, or
  // its first block:
  //
  //   r = passes / elapsed
  //
  // A film of 32 passes, 4 s after the last one, gives r = 8 passes/s. A
  // film that took no time measures nothing.
  void Measure(const Member& member, ProductFrameState& product_frame);

  // Measures what `member`'s film of `product_frame`'s product, just folded
  // whole, cost the coordinator node. The cost is the time from the film's
  // grant until now. Of that time, the film's folds took `film.folding`. Adds
  // the cost to the render node's film costs and to the frame's measures of it.
  // Then chooses T again.
  void Cost(Member& member, const ProductFrameState& product_frame);

  // Counts the slowdowns that a heartbeat of `member` of the frame says.
  // `devices` holds the live figures of its devices, in their order at the
  // join. A device slowed down counts the time since the heartbeat before,
  // for its reason. The first heartbeat counts from the measures' start.
  void Heard(const Member& member,
             std::span<const base::machine::LiveFigures> devices);

  // Chooses T again for each render node in the run whose films have a
  // cost (include/umbra/coordinator/run/film_interval.h). The choice counts the
  // render nodes in the run now. The coordinator node calls it as a film
  // changes a render node's cost. It calls it too as a render node joins or
  // leaves, which changes their number. The coordinator node logs each T that
  // changes at debug, and the render node's next block carries it. A held T
  // counts into the frame's measures at once, so the hint fires even when no
  // block follows.
  void Retime();

  // The render nodes that took part in the frame, in the order they
  // joined, with what the coordinator node measured of each. Called once the
  // frame has run. The report adds the figures the render nodes sent.
  [[nodiscard]] std::vector<RenderNodeFrame> Result();

 private:
  // Keeps `interval` as the frame's held T of `taking`'s render node. A T is
  // held when the budget asks for more than the longest T, and the longest
  // prevails. The kept T is the held one whose budget asked the most. It
  // gives the figures of the film-interval hint (frame_report.h). It counts
  // whether a block carries it or the frame ends first.
  static void NoteHeld(Taking& taking, const FilmInterval& interval);

  // Logs at debug that `member`'s T is now `chosen`'s. The line gives the
  // cost and the number of render nodes that T was chosen from. For a held
  // T, it gives what the budget asked for too.
  static void LogInterval(const Member& member, const FilmInterval& chosen);

  base::quantity::FrameIndex frame_;
  Members* members_;
  Pace* pace_;
  // What the coordinator node measures of each render node in the frame, by
  // render node number.
  std::map<base::quantity::RenderNodeId, Taking> taking_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
