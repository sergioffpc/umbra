// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The hints a frame's figures fire
// (docs/adr/0025-a-run-ends-with-measured-hints.md): when the figures show
// that the render waited on something outside umbra, the disk, the
// network, the memory or the CPU limits of a container, a hint says what
// held it back and which setting of the system would lift it.
//
// A hint names three things: what was measured, the figures of the run
// that show the problem (include/umbra/render/frame_statistics.h); what
// explains it, the state of the system they point at, read from the system
// itself (include/umbra/core/system_figures.h, and for a distributed
// render the link of each render node's connection,
// include/umbra/cluster/connection.h); and the remedy, the setting to
// change, as a command the user can run.
//
// A rule fires only when a figure of the run and a figure of the system
// agree on the cause: devices waiting for their films alone are no hint,
// devices waiting for their films on a connection whose buffer the kernel
// capped are. Where a rule needs a threshold, it is a constant of umbra's,
// chosen to stay quiet on a healthy machine: no phase shorter than a
// second fires one, since its time is too short to be worth a change of
// the system. The rules, by the name the report gives them:
//
//   memory-limit     1,000 major page faults or more in the frame, while
//                    the cgroup reached its memory limit
//   cpu-limit        the cgroup's CPU limit, below the CPUs umbra may run
//                    on, throttled it 10% of the frame or more
//   load-io          loading the stage blocked on IO half its time or more,
//                    while umbra read from the disk or a network mount
//   write-io         writing a product blocked on IO half its time or more,
//                    while umbra wrote to the disk or a network mount
//   network-buffer   a render node's devices waited for a film of theirs
//                    still being sent 10% of their render time or more,
//                    while a kernel caps the connection's buffer below the
//                    size umbra wants for it
//   retransmissions  1% or more of the TCP segments sent to a render node
//                    in the frame, and 100 or more, were sent again
//   too-few-passes   the frame had fewer passes than devices it fit, and
//                    its render took a second or more: some devices had
//                    nothing to render
//   film-interval    keeping a render node's films within the
//                    coordinator's budget for them needed a film interval
//                    beyond the longest, at which it was held: its films
//                    took more of the coordinator's time than the budget
//
// On a distributed render the coordinator evaluates them all
// (include/umbra/coordinator/coordinator.h): the first four once for
// itself and once per render node, on that render node's own figures and
// system, network-buffer, retransmissions and film-interval once per
// render node's connection, and too-few-passes once per frame.
// film-interval's two figures are of the run alone, the budget's T and
// the bound that held it, since what it finds is umbra's own choice
// (include/umbra/coordinator/film_interval.h); it fires with no threshold
// of its own.
//
// A remedy gives a value only when the value follows from what umbra
// measured: a memory limit from the peak RSS and the limit reached, a CPU
// limit from the CPUs umbra runs on, a buffer limit from the size umbra
// asks for. When the value depends on what umbra cannot measure, the
// throughput of a disk, the errors of a link, the hint gives the commands
// that measure it. umbra never changes the system, and never runs the
// commands it suggests: most need root, and change the machine for every
// other process on it.

#ifndef UMBRA_RENDER_HINTS_H_
#define UMBRA_RENDER_HINTS_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/core/system_figures.h"
#include "umbra/render/frame_statistics.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// One figure a hint read: its name, as the report keys it
// ("major_faults", "throttled_seconds"), and its value, bytes and counts
// whole, times in seconds, shares from 0 to 1.
struct HintFigure {
  // Its key in the report.
  std::string name;
  // Its value.
  double value = 0.0;
};

// A finding of a rule, with its evidence and its remedy.
struct Hint {
  // The rule that fired ("memory-limit"); the list is in the file's
  // description.
  std::string rule;
  // The render node it is about, by its host's name; empty for one about
  // this machine, or about the whole frame.
  std::string render_node;
  // The figures it read, of the run and of the system.
  std::vector<HintFigure> figures;
  // What was measured and what explains it, as a sentence or two.
  std::string finding;
  // The setting to change, as the commands that change it or measure it,
  // one per line.
  std::string remedy;
};

// What the rules read besides the frame's statistics: the state of the
// system over the frame, and where its files lie.
struct HintContext {
  // The system over the frame, from the start of its sync to the end of
  // its last write.
  core::SystemFigures system;
  // The load of the stage, for the first frame of the render, whose span
  // it precedes; none for a later frame, so that its hint fires once.
  std::optional<LoadStatistics> load;
  // The network file system the scene's file is on (core::
  // NetworkFileSystemOf); empty on a local one.
  std::string scene_file_system;
  // The network file system of each product's file, in the order of the
  // frame's products; empty for one on a local one.
  std::vector<std::string> product_file_systems;
};

// The hints `frame`'s figures fire, with those of `context`: memory-limit,
// cpu-limit, load-io and write-io, in that order, then of the products;
// none on a healthy machine. Each is about this machine: the caller that
// evaluates them on a render node's figures names it in each.
[[nodiscard]] std::vector<Hint> HintsOf(const FrameStatistics& frame,
                                        const HintContext& context);

// A render node's connection over a frame, as the network rules read it.
struct NodeLink {
  // The render node, by its host's name.
  std::string render_node;
  // Its devices' time rendering the frame, summed over its devices.
  PhaseTime rendering{};
  // Of that, the time its devices waited for passes while a film of theirs
  // was still being sent, summed over its devices: a film still going
  // holds the next one up, and the product's end with it.
  PhaseTime film_wait{};
  // The bytes the coordinator received from it over the frame: its films,
  // mostly.
  std::uint64_t received_bytes = 0;
  // The TCP segments the coordinator sent it over the frame, those sent
  // again included, and of those the segments sent again; 0 over a
  // transport in memory.
  std::uint64_t segments_sent = 0;
  std::uint64_t segments_retransmitted = 0;
  // The size umbra wants for each buffer of the connection, the
  // bandwidth-delay product it sizes them for, in bytes.
  std::uint64_t buffer_wanted = 0;
  // The smaller of the largest the render node's kernel lets the
  // connection's send buffer grow and the largest the coordinator's lets
  // its receive buffer grow, as far as either is known; none over a
  // transport in memory, or when neither kernel's limits can be read.
  std::optional<std::uint64_t> buffer_ceiling;
};

// The hints `link` fires: network-buffer, then retransmissions; none on a
// healthy link.
[[nodiscard]] std::vector<Hint> LinkHintsOf(const NodeLink& link);

// A frame's passes against the devices that rendered it, as the
// too-few-passes rule reads them.
struct PassSpread {
  // The frame's passes: each product's samples per pixel, summed.
  std::uint64_t passes = 0;
  // The devices the frame's render data fit, over every render node.
  std::uint64_t devices = 0;
  // The time the frame took to render, from its announcement to its last
  // film folded.
  PhaseTime render{};
  // The devices each render node of the frame announced as it joined, in
  // the order they joined: what the remedy counts the render nodes that
  // suffice from.
  std::vector<std::uint64_t> announced;
};

// The too-few-passes hint of `spread`; none when the frame has as many
// passes as devices, or took less than a second.
[[nodiscard]] std::optional<Hint> TooFewPassesHint(const PassSpread& spread);

// A render node's films against the coordinator's budget for them, as the
// film-interval rule reads them: see
// include/umbra/coordinator/film_interval.h.
struct FilmBudget {
  // The render node, by its host's name.
  std::string render_node;
  // The mean time of its films over the frame, from the coordinator's
  // grant to their fold whole, and of that, the time folding them; the
  // rest is receiving them, over the network or the loopback.
  PhaseTime film{};
  PhaseTime fold{};
  // The longest film interval the budget asked for it over the frame, and
  // the render nodes it was asked among.
  PhaseTime wanted{};
  std::uint64_t render_nodes = 0;
  // The longest film interval there is, at which it was held.
  PhaseTime longest{};
  // The share of the coordinator's time the films may take, from 0 to 1.
  double budget = 0.0;
  // The frames of the run.
  std::uint64_t frames = 0;
};

// The film-interval hint of `budget`; none when the interval it asked for
// is within the longest, or it measured no film.
[[nodiscard]] std::optional<Hint> FilmIntervalHint(const FilmBudget& budget);

// Whether `hint` is the same finding as `other`, about the same thing,
// though its figures may differ: the run writes each finding once.
[[nodiscard]] bool IsSameFinding(const Hint& hint, const Hint& other);

// The info line of `hint`: "hint: " and its finding, then its remedy, each
// of the remedy's lines indented under it.
[[nodiscard]] std::string HintLine(const Hint& hint);

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_RENDER_HINTS_H_
