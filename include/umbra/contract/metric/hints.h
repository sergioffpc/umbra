// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The hints that a frame's figures fire
// (docs/adr/0025-a-run-ends-with-measured-hints.md). umbra gives a hint
// when the render waited on something outside umbra: the disk, the
// network, the memory or the CPU limits of a container. The hint says what
// held the render back, and which setting of the system would lift it.
// umbra also gives a hint when a setting of its own held the render back:
// too many devices or render nodes for the frame's passes, or a device that
// renders too little to pay for itself.
//
// A hint names three things:
// 1. What was measured: the figures of the run that show the problem
//    (include/umbra/contract/metric/frame_statistics.h).
// 2. What explains it: the state of the system that the figures point at,
//    read from the system itself (include/umbra/base/machine/system_figures.h).
//    On a distributed render, this includes the link of each render node's
//    connection (include/umbra/network/transport/connection.h).
// 3. The remedy: the setting to change, as a command the user can run.
//
// A rule fires only when a figure of the run and a figure of the system
// agree on the cause. Devices that wait for their films are no hint alone.
// Devices that wait for their films on a connection whose buffer the
// kernel caps are a hint. Each threshold of a rule is a constant of
// umbra's, chosen to stay quiet on a healthy machine. Most rules ignore a
// phase shorter than a second: cpu-limit, cpu-pressure, memory-stall,
// load-io, write-io, checkpoint-io, device-throttled, device-share,
// network-buffer and too-few-passes. Such a phase is too short to be worth a
// change of the system.
//
// The rules, by the name the report gives them:
//
//   memory-limit     1,000 major page faults or more in the frame, while
//                    the cgroup reached its memory limit
//   memory-stall     memory.pressure's `some` was 10% of the frame or
//                    more, with 1,000 major page faults or more, while the
//                    cgroup did not reach its memory limit
//   cpu-limit        the cgroup's CPU limit, below the CPUs umbra may run
//                    on, throttled it 10% of the frame or more
//   cpu-pressure     cpu.pressure's `some` was 10% of the frame or more,
//                    while umbra's cgroup used under 90% of the CPUs it may
//                    run on, and cpu-limit does not fire
//   load-io          loading the stage blocked on IO half its time or more,
//                    while umbra read from the disk or the scene's file is
//                    on a network mount or an other mount
//   write-io         writing a product blocked on IO half its time or more,
//                    while umbra wrote to the disk or the product's file is
//                    on a network mount or an other mount
//   checkpoint-io    writing a checkpoint blocked on IO half its time or
//                    more, under the same conditions as write-io
//                    The time blocked on IO of these three rules is the
//                    larger of the cgroup's PSI and the sampled time of
//                    the resource the file is on
//                    (base::machine::BlockedOn).
//   device-throttled a device's clocks were slowed down, by heat or by its
//                    power cap, 10% of its render time or more
//   device-share     a device rendered under 5% as many of the frame's
//                    passes as the fastest device of its render node, which
//                    rendered 20 or more, and they rendered for a second or
//                    more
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
//                    coordinator node's budget for them needed a film interval
//                    beyond the longest, at which it was held: its films
//                    took more of the coordinator node's time than the budget
//
// On a distributed render the coordinator node evaluates every rule
// (include/umbra/coordinator/run/coordinator_node.h):
// - memory-limit, memory-stall, cpu-limit, cpu-pressure, load-io and
//   write-io once for the coordinator node, and once per render node, on that
//   render node's own figures and system;
// - checkpoint-io once for the coordinator node, which writes the checkpoints;
// - device-throttled once per device of a render node, on the slowdowns
//   its heartbeats said;
// - device-share once per device of a render node that the frame fit, on
//   the passes each of them rendered;
// - network-buffer, retransmissions and film-interval once per render
//   node's connection;
// - too-few-passes once per frame.
//
// cpu-pressure tells another process's load from umbra's own. umbra may
// keep every CPU it may run on busy. Then its own threads outnumber the
// CPUs, and no other process causes the pressure. The margin of 10% keeps
// the rule quiet for a frame whose CPUs are all but busy.
//
// device-share reads only figures of the run: each device's passes. The
// pull of the passes gives each device passes in the ratio of its speed. So
// few passes beside the fastest device's are a slow device. Its threshold
// is what the fastest device loses to it, measured by the combined case of
// BM_Render (src/contract/metric/device_hints.cc).
//
// film-interval reads only two figures of the run: the budget's T and the
// bound that held it. What it finds is umbra's own choice
// (include/umbra/coordinator/run/film_interval.h). So it fires with no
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
#include <string_view>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/machine/file_system.h"
#include "umbra/base/machine/system_figures.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/frame_statistics.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::metric {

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
  base::identity::HostName render_node;
  // The device the hint is about, by its name on its render node ("gpu0").
  // Empty when the hint is about no one device.
  std::string device;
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
  base::machine::SystemFigures system;
  // The load of the stage, for the first frame of the render only. The load
  // comes before that frame's span. A later frame has none, so the load-io
  // hint fires once.
  std::optional<LoadStatistics> load;
  // The file system that the scene's file is on (base::machine::FileSystemOf).
  base::machine::FileSystem scene_file_system;
  // The file system of each product's file, in the order of the frame's
  // products.
  std::vector<base::machine::FileSystem> product_file_systems;
  // The checkpoints written over the frame, in the order they were written.
  // Only the coordinator node writes them.
  std::vector<CheckpointWriteStatistics> checkpoints;
  // The file system of the checkpoint's file (base::machine::FileSystemOf).
  base::machine::FileSystem checkpoint_file_system;
};

// Returns the hints that `frame`'s figures fire, read with `context`. The
// order is memory-limit, memory-stall, cpu-limit, cpu-pressure, load-io,
// write-io for each product, then checkpoint-io for the first checkpoint
// that fires it. A healthy machine fires none. Each hint is about this machine.
// A caller that evaluates the rules on a render node's figures names the render
// node in each hint.
[[nodiscard]] std::vector<Hint> HintsOf(const FrameStatistics& frame,
                                        const HintContext& context);

// A render node's connection over a frame, as the network rules read it.
struct NodeLink {
  // The render node, by its host's name.
  base::identity::HostName render_node;
  // The time the render node's devices spent rendering the frame, summed
  // over its devices.
  PhaseTime rendering{};
  // The film wait, summed over the devices: the part of `rendering` they
  // waited for passes with none at hand, while a film of theirs went out. A
  // film still on its way holds up the next one, and the product's end with
  // it. A device that stepped aside adds nothing to it.
  PhaseTime film_wait{};
  // The bytes the coordinator node received from the render node over the
  // frame, mostly its films.
  base::quantity::Bytes received_bytes{0};
  // The TCP segments the coordinator node sent the render node over the frame,
  // those sent again included. Then the segments among them that were sent
  // again. Both are 0 over a transport in memory.
  base::quantity::SegmentCount segments_sent;
  base::quantity::SegmentCount segments_retransmitted;
  // The size umbra wants for each buffer of the connection: the
  // bandwidth-delay product that umbra sizes the buffers for.
  base::quantity::Bytes buffer_wanted{0};
  // The largest size the connection's buffers may grow to. It is the
  // smaller of two kernel limits, as far as either is known:
  // - the render node's kernel limits the send buffer;
  // - the coordinator node's kernel limits the receive buffer.
  // None over a transport in memory, or when neither kernel's limits can be
  // read.
  std::optional<base::quantity::Bytes> buffer_ceiling;
};

// Returns the hints that `link` fires: network-buffer, then
// retransmissions. A healthy link fires none.
[[nodiscard]] std::vector<Hint> LinkHintsOf(const NodeLink& link);

// A device's slowdowns over a frame, as the device-throttled rule reads
// them.
struct DeviceThrottle {
  // The device's render node, by its host's name.
  base::identity::HostName render_node;
  // The device, by its name on its render node.
  std::string device;
  // The time the device spent rendering the frame, summed over the
  // products.
  PhaseTime rendering{};
  // The time its clocks were slowed down by heat.
  PhaseTime thermal{};
  // The time its clocks were slowed down by its power cap or a power brake.
  PhaseTime power{};
};

// Returns the reason that slowed a device down longest, from its time
// slowed down by heat, `thermal`, and by its power cap, `power`. It is
// "power" or "thermal", or empty when the device was not slowed down.
[[nodiscard]] std::string_view ThrottleReasonOf(PhaseTime thermal,
                                                PhaseTime power);

// Returns the device-throttled hint of `throttle`. None when the device was
// slowed down less than a tenth of its render, or rendered for less than a
// second. The hint names the reason that slowed the device down longest.
[[nodiscard]] std::optional<Hint> DeviceThrottledHint(
    const DeviceThrottle& throttle);

// A frame's passes against the devices that rendered it, as the
// too-few-passes rule reads them.
struct PassSpread {
  // The frame's passes: each product's samples per pixel, summed.
  base::quantity::PassTotal passes;
  // The devices the frame's render data fit, over every render node.
  base::quantity::DeviceCount devices;
  // The time the frame took to render, from its announcement to its last
  // partial film folded.
  PhaseTime render{};
  // The devices that each render node of the frame announced as it joined,
  // in the order the render nodes joined. The remedy counts from these the
  // render nodes that suffice.
  std::vector<base::quantity::DeviceCount> announced;
};

// Returns the too-few-passes hint of `spread`. None when the frame has at
// least as many passes as devices, or rendered in less than a second.
[[nodiscard]] std::optional<Hint> TooFewPassesHint(const PassSpread& spread);

// The passes one device rendered of a frame, as the device-share rule reads
// them.
struct DevicePasses {
  // The device, by its name on its render node ("cpu0").
  std::string device;
  // The passes it rendered, summed over the frame's products.
  base::quantity::PassTotal passes;
};

// A render node's devices and the passes each rendered of a frame, as the
// device-share rule reads them.
struct DeviceShares {
  // The render node, by its host's name.
  base::identity::HostName render_node;
  // The longest time one of its devices spent rendering the frame, summed
  // over the products.
  PhaseTime rendering{};
  // Each device the frame fit, in the render node's order of its devices.
  std::vector<DevicePasses> devices;
};

// Returns the device-share hints of `shares`, one per device that rendered
// under 5% as many passes as the fastest device, in the devices' order.
// Each remedy names the --devices that leaves out every such device. None
// for a render node of one device, one whose fastest device rendered fewer
// than 20 passes, or one whose devices rendered for less than a second.
[[nodiscard]] std::vector<Hint> DeviceShareHints(const DeviceShares& shares);

// A render node's partial films against the coordinator node's budget for them,
// as the film-interval rule reads them. See
// include/umbra/coordinator/run/film_interval.h.
struct FilmBudget {
  // The render node, by its host's name.
  base::identity::HostName render_node;
  // The mean time of the render node's films over the frame, from the
  // coordinator node's grant until the whole film is folded. Then the part of
  // that time spent folding. The rest is receiving the film, over the
  // network or the loopback.
  PhaseTime film{};
  PhaseTime fold{};
  // The longest film interval that the budget asked for this render node
  // over the frame. Then the number of render nodes it was asked among.
  PhaseTime wanted{};
  base::quantity::RenderNodeCount render_nodes;
  // The longest film interval there is, at which the render node was held.
  PhaseTime longest{};
  // The share of the coordinator node's time that the films may take.
  base::quantity::Fraction budget{0.0F};
  // The frames of the run. More than one turns the remedy to a render farm.
  base::quantity::FrameCount frames;
};

// Returns the film-interval hint of `budget`. None when the interval asked
// for is within the longest, or when no film was measured.
[[nodiscard]] std::optional<Hint> FilmIntervalHint(const FilmBudget& budget);

// Whether `hint` and `other` are the same finding: the same rule, about
// the same render node and device. Their figures may differ. The run writes
// each finding once.
[[nodiscard]] bool IsSameFinding(const Hint& hint, const Hint& other);

// Returns the info line of `hint`: "hint: " and its finding, then each
// line of its remedy, indented under the finding.
[[nodiscard]] std::string HintLine(const Hint& hint);

}  // namespace umbra::contract::metric

UMBRA_ASSUME_NONNULL_END
