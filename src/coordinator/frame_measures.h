// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the coordinator measures of each render node over one frame, from
// which its blocks are sized and its entry of the frame's report is made
// (RenderNodeFrame, include/umbra/coordinator/frame_report.h): its rate on
// each product, from its films folded whole, the cost of its films to the
// coordinator, from which its T is chosen
// (include/umbra/coordinator/film_interval.h), and what crossed its
// connection. A render node's measures are taken from the frame's start, or
// its join, until it goes, or the frame ends. The frame's rounds are
// frame_run.h's, and its passes frame_passes.h's.

#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "members.h"
#include "product_frame_state.h"
#include "umbra/cluster/connection.h"
#include "umbra/coordinator/film_interval.h"
#include "umbra/coordinator/frame_report.h"
#include "umbra/core/safety.h"
#include "umbra/remote/liveness.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// The rate of each render node on each product, in passes per second, by
// the render node's number and the product's index in the RenderSettings'
// order: kept from frame to frame, so that a product frame starts from
// the rate of the same product at the frame before.
using Rates = std::map<std::pair<std::uint32_t, std::uint32_t>, double>;

// What sizes the render nodes' blocks: their rates, and the clock that
// times their films; each render node's T is its own (Member).
struct Pace {
  // Kept from frame to frame.
  Rates rates;
  // Outlives the run.
  const remote::Clock* clock;
};

// Whether a render node gone from the run was lost, or left.
enum class Loss : std::uint8_t { kLost, kLeft };

// What the coordinator measures of each render node over one frame.
class FrameMeasures {
 public:
  // The measures of frame `frame` of the render nodes of `members`, timed
  // by, and their rates kept in, `pace`; both outlive it.
  FrameMeasures(std::uint32_t frame,
                Members& members UMBRA_LIFETIME_CAPTURE_BY_THIS,
                Pace& pace UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : frame_(frame), members_(&members), pace_(&pace) {}

  // Whether a render node's measures of the frame are still being taken.
  enum class Open : std::uint8_t { kNo, kYes };

  // What the coordinator measures of a render node over the frame.
  struct Taking {
    // Its connection's received bytes and link as the frame started for it.
    std::uint64_t received = 0;
    std::optional<cluster::LinkFigures> link;
    // The measures so far, and the passes and times its rate is of.
    NodeMeasures measures;
    std::uint64_t rated_passes = 0;
    double rated_seconds = 0.0;
    // The T of the blocks handed to it, in seconds, summed, and those
    // blocks; the costs of its films folded and of their folds, in seconds,
    // summed, and those films.
    double interval_seconds = 0.0;
    std::uint64_t blocks = 0;
    double film_seconds = 0.0;
    double fold_seconds = 0.0;
    std::uint64_t films_timed = 0;
    // Whether it is still measured, and whether it was lost or left, and
    // why, once it went.
    Open open = Open::kYes;
    Loss loss = Loss::kLost;
    std::string gone;
  };

  // Starts measuring each render node in the run over the frame.
  void StartTakingLive();

  // Starts measuring `member` over the frame, unless it is already.
  void StartTaking(const Member& member);

  // Stops measuring `member`, `taking`'s: what crossed its connection
  // since the frame started for it.
  static void StopTaking(const Member& member, Taking& taking);

  // The devices that fit the frame on `member`, as its kCommitted said;
  // none when it did not commit it.
  [[nodiscard]] std::optional<std::uint32_t> FitOf(const Member& member) const;

  // The measures of `member` over the frame, started if they were not.
  [[nodiscard]] Taking& TakingOf(const Member& member);

  // Counts `interval`, the T of a block handed, into `taking`'s: its mean
  // T, and the T held at the longest whose budget asked most, if it was.
  static void CountInterval(Taking& taking, const FilmInterval& interval);

  // Measures `member`'s rate on `film`'s product from its film of the
  // passes of `film.arriving` that has just folded whole: its passes over
  // the time since its last film, or its first block. A film that took no
  // time measures nothing.
  void Measure(const Member& member, ProductFrameState& film);

  // Measures what `member`'s film of `film`'s product, just folded whole,
  // cost the coordinator: the time from its grant until now, of which its
  // folds took `film.folding`. Adds it to the render node's film costs and
  // to the frame's measures of it, and chooses T again.
  void Cost(Member& member, const ProductFrameState& film);

  // Chooses T again for each render node in the run whose films have a
  // cost, among the render nodes in the run now
  // (include/umbra/coordinator/film_interval.h): as a film changes a
  // render node's cost, and as one joins or leaves, which changes their
  // number. Each T that changes is logged at debug; its next block carries
  // it. A T the longest held counts into the frame's measures at once, so
  // that the hint fires though no block follows.
  void Retime();

  // The render nodes that took part in the frame, in the order they
  // joined, with what the coordinator measured of each, once the frame has
  // run: their figures are the report's to add.
  [[nodiscard]] std::vector<RenderNodeFrame> Result();

 private:
  // Keeps `interval` as the frame's T held at the longest of `taking`'s
  // render node if the longest held it and its budget asked more than any
  // before: the film-interval hint's figures (frame_report.h), whether a
  // block carries it or the frame ends first.
  static void NoteHeld(Taking& taking, const FilmInterval& interval);

  // Logs at debug that `member`'s T is now `chosen`'s, with the cost and
  // the number of render nodes it was chosen from, and what the budget
  // asked for when the longest held it.
  static void LogInterval(const Member& member, const FilmInterval& chosen);

  std::uint32_t frame_;
  Members* members_;
  Pace* pace_;
  // What it measures of each render node that takes part in the frame, by
  // its number.
  std::map<std::uint32_t, Taking> taking_;
};

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END
