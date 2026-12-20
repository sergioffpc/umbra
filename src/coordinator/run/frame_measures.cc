// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node measures each render node over a frame. See
// frame_measures.h.
//
// 1. Folding a film. A film folded whole gives two measures:
//    a. the render node's rate on the product, from the time since its
//       last film, or its first block;
//    b. the film's cost, from its grant until now.
// 2. Choosing T. The coordinator node chooses T again for every render node as
//    a cost changes, and as a render node joins or leaves.
// 3. Taking the measures. A render node's measures run from the frame's
//    start, or its join, until it goes or the frame ends. They range from
//    the bytes its connection received to the passes it returned.
// 4. Hearing a heartbeat. Each device whose live figures say why its
//    clocks slow down counts the time since the heartbeat before, for that
//    reason. A device whose figures cannot say has no slowdowns.

#include "frame_measures.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "members.h"
#include "product_frame_state.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/plural.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/film_interval.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"

namespace umbra::coordinator::run {
namespace {

// Counts `since` into the slowdowns of `device` in `measures`, for
// `slowdown`. A device not slowed down gets an entry of no time, which says
// that its figures can tell.
void CountSlowdown(NodeMeasures& measures, const std::string& device,
                   base::machine::Slowdown slowdown,
                   contract::metric::PhaseTime since) {
  auto found =
      std::ranges::find(measures.slowdowns, device, &DeviceSlowdowns::device);
  if (found == measures.slowdowns.end()) {
    measures.slowdowns.push_back(
        {.device = device, .thermal = {}, .power = {}});
    found = std::prev(measures.slowdowns.end());
  }
  if (slowdown == base::machine::Slowdown::kThermal) {
    found->thermal += since;
  } else if (slowdown == base::machine::Slowdown::kPower) {
    found->power += since;
  }
}

// The segments counted from `start` to `end`. The kernel counts them in 32
// bits, which wrap, and a replaced connection counts from 0 again. A count
// that fell gives 0.
base::quantity::SegmentCount Growth(base::quantity::SegmentCount start,
                                    base::quantity::SegmentCount end) {
  return end >= start ? end - start : base::quantity::SegmentCount();
}

}  // namespace

std::vector<RenderNodeFrame> FrameMeasures::Result() {
  std::vector<RenderNodeFrame> nodes;
  for (const Member* const member : members_->accepted()) {
    const auto taking = taking_.find(member->figures.number);
    if (taking == taking_.end()) {
      continue;
    }
    if (taking->second.open == Open::kYes) {
      StopTaking(*member, taking->second);
    }
    RenderNodeFrame& node = nodes.emplace_back();
    node.number = member->figures.number;
    node.host = member->figures.host;
    node.devices = member->figures.devices;
    node.fit = FitOf(*member);
    node.measures = taking->second.measures;
    node.lost =
        taking->second.loss == Loss::kLost && !taking->second.gone.empty()
            ? RenderNodeFrame::Lost::kYes
            : RenderNodeFrame::Lost::kNo;
    node.gone = taking->second.gone;
  }
  return nodes;
}

void FrameMeasures::StartTakingLive() {
  for (const Member* const member : members_->accepted()) {
    if (member->IsLive()) {
      StartTaking(*member);
    }
  }
}

void FrameMeasures::StartTaking(const Member& member) {
  const network::transport::Connection& connection = *member.link.control;
  taking_.try_emplace(member.figures.number,
                      Taking{
                          .received = connection.figures().received_bytes,
                          .link = connection.link(),
                          .measures = {},
                          .rated_passes = {},
                          .rated = {},
                          .intervals = {},
                          .blocks = 0,
                          .film_costs = {},
                          .fold_costs = {},
                          .films_timed = 0,
                          .heard = (*pace_->clock)(),
                          .open = Open::kYes,
                          .loss = Loss::kLost,
                          .gone = {},
                      });
}

void FrameMeasures::StopTaking(const Member& member, Taking& taking) {
  const network::transport::Connection& connection = *member.link.control;
  NodeMeasures& measures = taking.measures;
  measures.received_bytes =
      connection.figures().received_bytes - taking.received;
  if (const auto link = connection.link(); link.has_value()) {
    const network::transport::LinkFigures before = taking.link.value_or(*link);
    measures.segments_sent = Growth(before.segments_sent, link->segments_sent);
    measures.segments_retransmitted =
        Growth(before.segments_retransmitted, link->segments_retransmitted);
    measures.receive_buffer_ceiling = link->receive_buffer_ceiling;
  }
  if (taking.rated > std::chrono::duration<double>::zero()) {
    // A rate is passes per second.
    measures.rate =
        static_cast<double>(taking.rated_passes.Value()) / taking.rated.count();
  }
  if (taking.blocks > 0) {
    measures.film_interval =
        taking.intervals / static_cast<double>(taking.blocks);
  }
  if (taking.films_timed > 0) {
    const auto films = static_cast<double>(taking.films_timed);
    measures.film_cost = taking.film_costs / films;
    measures.folding_cost = taking.fold_costs / films;
  }
  taking.open = Open::kNo;
}

std::optional<std::uint32_t> FrameMeasures::FitOf(const Member& member) const {
  for (const network::protocol::CommittedFrame& committed :
       member.figures.commits) {
    if (committed.frame == frame_) {
      return static_cast<std::uint32_t>(std::ranges::count(
          committed.devices, network::protocol::DeviceFit::kFits,
          &network::protocol::DeviceCommit::fit));
    }
  }
  return std::nullopt;
}

FrameMeasures::Taking& FrameMeasures::TakingOf(const Member& member) {
  StartTaking(member);
  return taking_.at(member.figures.number);
}

void FrameMeasures::Heard(const Member& member,
                          std::span<const base::machine::LiveFigures> devices) {
  Taking& taking = TakingOf(member);
  const auto now = (*pace_->clock)();
  const contract::metric::PhaseTime since = now - taking.heard;
  taking.heard = now;
  const std::size_t count =
      std::min(devices.size(), member.figures.devices.size());
  for (std::size_t index = 0; index < count; ++index) {
    const std::optional<base::machine::Slowdown> slowdown =
        devices.subspan(index).front().slowdown;
    if (slowdown.has_value()) {
      CountSlowdown(taking.measures, member.figures.devices.at(index).name,
                    *slowdown, since);
    }
  }
}

void FrameMeasures::CountInterval(Taking& taking,
                                  const FilmInterval& interval) {
  taking.intervals += interval.interval;
  ++taking.blocks;
  NoteHeld(taking, interval);
}

void FrameMeasures::NoteHeld(Taking& taking, const FilmInterval& interval) {
  std::optional<FilmInterval>& held = taking.measures.film_interval_held;
  if (interval.IsHeld() &&
      (!held.has_value() || interval.wanted > held->wanted)) {
    held = interval;
  }
}

void FrameMeasures::Measure(const Member& member,
                            ProductFrameState& product_frame) {
  const auto now = (*pace_->clock)();
  const auto since =
      product_frame.since.try_emplace(member.figures.number, now).first;
  const std::chrono::duration<double> elapsed = now - since->second;
  since->second = now;
  const base::quantity::PassCount arrived = product_frame.arriving.passes();
  if (arrived == base::quantity::PassCount() || elapsed.count() <= 0.0) {
    return;
  }
  const double rate = static_cast<double>(arrived.Value()) / elapsed.count();
  pace_->rates[{member.figures.number, product_frame.figures.product}] = rate;
  Taking& taking = TakingOf(member);
  taking.rated_passes += base::quantity::TotalOf(arrived);
  taking.rated += elapsed;
  UMBRA_LOG_DEBUG(kCluster, "rate: {}, product {}, {:.3g} passes/s",
                  member.Name(), product_frame.figures.product, rate);
}

void FrameMeasures::Cost(Member& member,
                         const ProductFrameState& product_frame) {
  const std::chrono::duration<double> cost =
      (*pace_->clock)() - product_frame.granted;
  member.film_costs.Add(product_frame.figures.product, cost);
  Taking& taking = TakingOf(member);
  taking.film_costs += cost;
  taking.fold_costs += product_frame.folding;
  ++taking.films_timed;
  Retime();
}

void FrameMeasures::Retime() {
  const base::quantity::RenderNodeCount live(static_cast<std::uint32_t>(
      std::ranges::count_if(members_->accepted(), &Member::IsLive)));
  for (Member* const member : members_->accepted()) {
    const auto cost = member->film_costs.PerInterval();
    if (!member->IsLive() || !cost.has_value()) {
      continue;
    }
    const FilmInterval chosen = FilmIntervalOf(*cost, live);
    if (chosen.interval != member->film_interval.interval) {
      LogInterval(*member, chosen);
    }
    member->film_interval = chosen;
    NoteHeld(TakingOf(*member), chosen);
  }
}

void FrameMeasures::LogInterval(const Member& member,
                                const FilmInterval& chosen) {
  const std::string held = chosen.IsHeld() ? std::format(", held from {:.3g} s",
                                                         chosen.wanted.count())
                                           : std::string();
  UMBRA_LOG_DEBUG(kCluster,
                  "film interval: {}, film cost {:.3g} s, {} {}, T {:.3g} s{}",
                  member.Name(), chosen.cost.count(), chosen.render_nodes,
                  base::diagnostic::Plural(chosen.render_nodes, "render node",
                                           "render nodes"),
                  chosen.interval.count(), held);
}

}  // namespace umbra::coordinator::run
