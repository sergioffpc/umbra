// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The hints that a frame's figures fire
// (docs/adr/0025-a-run-ends-with-measured-hints.md). umbra gives a hint
// when the render waited on something outside umbra: the disk, the
// network, the memory or the CPU limits of a container. The hint says what
// held the render back, and which setting of the system would lift it.
//
// A hint names three things:
// 1. What was measured: the figures of the run that show the problem
//    (include/umbra/render/frame_statistics.h).
// 2. What explains it: the state of the system that the figures point at,
//    read from the system itself (include/umbra/core/system_figures.h). On
//    a distributed render, this includes the link of each render node's
//    connection (include/umbra/cluster/connection.h).
// 3. The remedy: the setting to change, as a command the user can run.
//
// A rule fires only when a figure of the run and a figure of the system
// agree on the cause. Devices that wait for their films are no hint alone.
// Devices that wait for their films on a connection whose buffer the
// kernel caps are a hint. Each threshold of a rule is a constant of
// umbra's, chosen to stay quiet on a healthy machine. Five rules ignore a
// phase shorter than a second: cpu-limit, load-io, write-io,
// network-buffer and too-few-passes. Such a phase is too short to be worth
// a change of the system.
//
// The rules, by the name the report gives them:
//
//   memory-limit     1,000 major page faults or more in the frame, while
//                    the cgroup reached its memory limit
//   cpu-limit        the cgroup's CPU limit, below the CPUs umbra may run
//                    on, throttled it 10% of the frame or more
//   load-io          loading the stage blocked on IO half its time or more,
//                    while umbra read from the disk or the scene's file is
//                    on a network mount
//   write-io         writing a product blocked on IO half its time or more,
//                    while umbra wrote to the disk or the product's file is
//                    on a network mount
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
// On a distributed render the coordinator evaluates every rule
// (include/umbra/coordinator/coordinator.h):
// - memory-limit, cpu-limit, load-io and write-io once for the coordinator,
//   and once per render node, on that render node's own figures and system;
// - network-buffer, retransmissions and film-interval once per render
//   node's connection;
// - too-few-passes once per frame.
//
// film-interval reads only two figures of the run: the budget's T and the
// bound that held it. What it finds is umbra's own choice
// (include/umbra/coordinator/film_interval.h). So it fires with no
// threshold of its own.
//
// A remedy gives a value only when the value follows from what umbra
// measured. A memory limit follows from the peak RSS and the limit
// reached. A CPU limit follows from the CPUs umbra runs on. A buffer limit
// follows from the size umbra asks for. Other values depend on what umbra
// cannot measure, such as the throughput of a disk or the errors of a
// link. For those, the hint gives the commands that measure them. umbra
// never changes the system, and never runs the commands it suggests. Most
// of them need root, and change the machine for every other process on it.

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/core/system_figures.h"
#include "umbra/render/frame_statistics.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// One figure that a hint read, as the report keys it.
struct HintFigure {
  // The figure's key in the report ("major_faults", "throttled_seconds").
  std::string name;
  // The figure's value. Bytes and counts are whole, times are in seconds,
  // and shares run from 0 to 1.
  double value = 0.0;
};

// A finding of a rule, with its evidence and its remedy.
struct Hint {
  // The rule that fired ("memory-limit"). The file's description lists
  // the rules.
  std::string rule;
  // The render node the hint is about, by its host's name. Empty when the
  // hint is about this machine, or about the whole frame.
  std::string render_node;
  // The figures the rule read, of the run and of the system.
  std::vector<HintFigure> figures;
  // What was measured and what explains it, in a sentence or two.
  std::string finding;
  // The setting to change: the commands that change it or measure it, one
  // per line.
  std::string remedy;
};

// What the rules read besides the frame's statistics: the state of the
// system over the frame, and where the frame's files lie.
struct HintContext {
  // The system over the frame, from the start of its sync to the end of
  // its last write.
  core::SystemFigures system;
  // The load of the stage, for the first frame of the render only. The load
  // comes before that frame's span. A later frame has none, so the load-io
  // hint fires once.
  std::optional<LoadStatistics> load;
  // The network file system that the scene's file is on
  // (core::NetworkFileSystemOf). Empty on a local file system.
  std::string scene_file_system;
  // The network file system of each product's file, in the order of the
  // frame's products. Empty for a file on a local file system.
  std::vector<std::string> product_file_systems;
};

// Returns the hints that `frame`'s figures fire, read with `context`. The
// order is memory-limit, cpu-limit, load-io, then write-io for each
// product. A healthy machine fires none. Each hint is about this machine. A
// caller that evaluates the rules on a render node's figures names the
// render node in each hint.
[[nodiscard]] std::vector<Hint> HintsOf(const FrameStatistics& frame,
                                        const HintContext& context);

// A render node's connection over a frame, as the network rules read it.
struct NodeLink {
  // The render node, by its host's name.
  std::string render_node;
  // The time the render node's devices spent rendering the frame, summed
  // over its devices.
  PhaseTime rendering{};
  // The part of `rendering` that the devices waited for passes while a film
  // of theirs was still being sent, summed over the devices. A film still
  // on its way holds up the next one, and the product's end with it.
  PhaseTime film_wait{};
  // The bytes the coordinator received from the render node over the
  // frame, mostly its films.
  std::uint64_t received_bytes = 0;
  // The TCP segments the coordinator sent the render node over the frame,
  // those sent again included. Then the segments among them that were sent
  // again. Both are 0 over a transport in memory.
  std::uint64_t segments_sent = 0;
  std::uint64_t segments_retransmitted = 0;
  // The size umbra wants for each buffer of the connection, in bytes: the
  // bandwidth-delay product that umbra sizes the buffers for.
  std::uint64_t buffer_wanted = 0;
  // The largest size the connection's buffers may grow to, in bytes. It is
  // the smaller of two kernel limits, as far as either is known:
  // - the render node's kernel limits the send buffer;
  // - the coordinator's kernel limits the receive buffer.
  // None over a transport in memory, or when neither kernel's limits can be
  // read.
  std::optional<std::uint64_t> buffer_ceiling;
};

// Returns the hints that `link` fires: network-buffer, then
// retransmissions. A healthy link fires none.
[[nodiscard]] std::vector<Hint> LinkHintsOf(const NodeLink& link);

// A frame's passes against the devices that rendered it, as the
// too-few-passes rule reads them.
struct PassSpread {
  // The frame's passes: each product's samples per pixel, summed.
  std::uint64_t passes = 0;
  // The devices the frame's render data fit, over every render node.
  std::uint64_t devices = 0;
  // The time the frame took to render, from its announcement to its last
  // partial film folded.
  PhaseTime render{};
  // The devices that each render node of the frame announced as it joined,
  // in the order the render nodes joined. The remedy counts from these the
  // render nodes that suffice.
  std::vector<std::uint64_t> announced;
};

// Returns the too-few-passes hint of `spread`. None when the frame has at
// least as many passes as devices, or rendered in less than a second.
[[nodiscard]] std::optional<Hint> TooFewPassesHint(const PassSpread& spread);

// A render node's partial films against the coordinator's budget for them,
// as the film-interval rule reads them. See
// include/umbra/coordinator/film_interval.h.
struct FilmBudget {
  // The render node, by its host's name.
  std::string render_node;
  // The mean time of the render node's films over the frame, from the
  // coordinator's grant until the whole film is folded. Then the part of
  // that time spent folding. The rest is receiving the film, over the
  // network or the loopback.
  PhaseTime film{};
  PhaseTime fold{};
  // The longest film interval that the budget asked for this render node
  // over the frame. Then the number of render nodes it was asked among.
  PhaseTime wanted{};
  std::uint64_t render_nodes = 0;
  // The longest film interval there is, at which the render node was held.
  PhaseTime longest{};
  // The share of the coordinator's time that the films may take, from 0
  // to 1.
  double budget = 0.0;
  // The frames of the run. More than one turns the remedy to a render farm.
  std::uint64_t frames = 0;
};

// Returns the film-interval hint of `budget`. None when the interval asked
// for is within the longest, or when no film was measured.
[[nodiscard]] std::optional<Hint> FilmIntervalHint(const FilmBudget& budget);

// Whether `hint` and `other` are the same finding: the same rule, about
// the same render node. Their figures may differ. The run writes each
// finding once.
[[nodiscard]] bool IsSameFinding(const Hint& hint, const Hint& other);

// Returns the info line of `hint`: "hint: " and its finding, then each
// line of its remedy, indented under the finding.
[[nodiscard]] std::string HintLine(const Hint& hint);

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END
