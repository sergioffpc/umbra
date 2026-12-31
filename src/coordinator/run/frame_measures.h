// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the coordinator node measures of each render node over one frame. It
// needs the measures for two things:
//
// - the size of the zones, and the film interval T
//   (include/umbra/coordinator/run/film_interval.h);
// - the render node's part of the frame's report
//   (include/umbra/coordinator/run/frame_report.h).
//
// It measures four things:
//
// 1. The rate: how many passes per second the render node renders of a product.
//    It comes from the films. Say that a film with 32 passes is folded 4 s
//    after the one before. The rate is 32 / 4 = 8 passes per second. For the
//    first film, the time counts from the first zone.
// 2. The cost of each film to the coordinator node, from which T is chosen.
// 3. What crossed the connection: the bytes received, and the pieces of data
//    that TCP had to send again.
// 4. For how long each device ran slowed down, by heat or by its power limit.
//    The heartbeats say it.
//
// A render node is measured from the start of the frame, or from when it
// joined, until the frame ends or the render node is gone. frame_run.h runs the
// frame, and frame_passes.h hands out its passes.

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
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/coordinator/run/film_interval.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/transport/connection.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// The rate of each render node on each product, in passes per second, by the
// number of the render node and the index of the product. The rates stay from
// frame to frame, so a product frame starts from the rate of the frame before.
using Rates = std::map<
    std::pair<base::identity::RenderNodeId, base::quantity::ProductIndex>,
    double>;

// What sizes the zones: the rates, and the clock that times the films. T is in
// each Member.
struct Pace {
  // See Rates.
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
    // What the connection had received and sent when the measures started.
    base::quantity::Bytes received{0};
    std::optional<network::transport::LinkFigures> link;
    // The measures so far, and the passes and the time from which the rate over
    // the frame comes.
    NodeMeasures measures;
    double rated_passes = 0.0;
    std::chrono::duration<double> rated{};
    // The passes of the image folded from the render node's films, and taken
    // back from it, each a sum of parts of passes of the image
    // (ProductFrameState::ImagePassesOf). The measures round only these sums
    // (WholePassesOf).
    double folded_passes = 0.0;
    double returned_passes = 0.0;
    // Sums, for the means of the report: the T of the zones handed to the
    // render node, with the number of zones; the costs of its films, and the
    // part of them spent folding, with the number of films.
    std::chrono::duration<double> intervals{};
    std::uint64_t zones = 0;
    std::chrono::duration<double> film_costs{};
    std::chrono::duration<double> fold_costs{};
    std::uint64_t films_timed = 0;
    // When the render node's heartbeat before was heard, or when its
    // measures started.
    std::chrono::steady_clock::time_point heard;
    // Whether the render node is still measured. When it is gone: whether it
    // was lost or left, and why.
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

  // Counts `interval`, the T of a zone just handed out, into `taking`, for the
  // mean T of the report. Notes it too when it is held (NoteHeld).
  static void CountInterval(Taking& taking, const FilmInterval& interval);

  // Measures the rate of `member` on the product of `product_frame`, from the
  // film that has just folded whole and that holds the passes of
  // `product_frame.arriving`. A film without passes, or after no time, measures
  // nothing.
  void Measure(const Member& member, ProductFrameState& product_frame);

  // Measures what the film of `member` that has just folded whole cost: the
  // time since it was granted, of which `product_frame.folding` went into
  // folding. Then chooses T again.
  void Cost(Member& member, const ProductFrameState& product_frame);

  // Counts what a heartbeat of `member` says of its devices. `devices` holds
  // their live figures, in the order of the join. A device that is slowed down
  // counts the whole time since the heartbeat before, for the reason that it
  // gives. The first heartbeat counts from the start of the measures.
  void Heard(const Member& member,
             std::span<const base::machine::LiveFigures> devices);

  // Chooses T again for each render node in the run that has sent a film
  // (include/umbra/coordinator/run/film_interval.h). It is called when a film
  // changes a cost, and when a render node joins or is gone. Logs each T that
  // changes, at debug. The next zone of the render node carries its new T.
  void Retime();

  // The render nodes that took part in the frame, in the order they
  // joined, with what the coordinator node measured of each. Called once the
  // frame has run. The report adds the figures the render nodes sent.
  [[nodiscard]] std::vector<RenderNodeFrame> Result();

 private:
  // Notes `interval` when T is held: the rule asks for more than the longest T,
  // and gets the longest. Of all the times in the frame, the one that asked for
  // the most stays. The film-interval hint is made from it
  // (include/umbra/coordinator/run/frame_report.h).
  static void NoteHeld(Taking& taking, const FilmInterval& interval);

  // Logs at debug the new T of `member`, with the cost and the number of render
  // nodes that it was chosen from. For a held T, it also gives what the rule
  // asked for.
  static void LogInterval(const Member& member, const FilmInterval& chosen);

  base::quantity::FrameIndex frame_;
  Members* members_;
  Pace* pace_;
  // What the coordinator node measures of each render node in the frame, by
  // render node number.
  std::map<base::identity::RenderNodeId, Taking> taking_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
