// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The hints: advice that umbra gives at the end of a run, on what held the
// render back and what to do about it. This file owns what a hint is, and the
// rules that give one (docs/adr/0025-a-run-ends-with-measured-hints.md).
//
// The problem. A render may be slow for a reason outside umbra. A container
// allows it too few processors, or the scene is on a slow server. The figures
// of the run show that time was lost
// (include/umbra/contract/metric/frame_statistics.h). They do not say which
// setting of the system to change, and most users do not know those settings.
//
// The solution. umbra compares the figures of the run with the state of the
// system. When they point at one cause, it gives a hint, which says three
// things:
//
// 1. what was measured, in the figures of the run;
// 2. what explains it, in the state of the system
//    (include/umbra/base/machine/system_figures.h);
// 3. the remedy: the setting to change, as a command that the user can run.
//
// For example:
//
//   hint: the container's CPU limit, 4 CPUs, stopped umbra in 120 of
//         the frame's 400 quota periods (30%); its threads may run on 32 CPUs.
//         Give the container the CPUs umbra runs on:
//         podman run --cpus=32 ...
//
// Two figures that agree. A wrong hint costs the user more than a missing one.
// So most rules need a figure of the run and a figure of the system that agree.
// In the example, the limit alone is no hint, because umbra may never have
// reached it. The 120 periods and the limit below 32 CPUs together are one.
// Some rules need the run's figures alone. Three of them find a choice of the
// run itself: too many devices for the passes, a device that renders too little
// to pay for itself, or too many render nodes for the coordinator node. The
// fourth is retransmissions, since a healthy link sends almost nothing again.
//
// Thresholds. Most rules have a threshold, a constant chosen to stay quiet on a
// healthy machine. A phase shorter than a second is not worth a change of the
// system. So every rule asks for a second or more, except memory-limit,
// retransmissions and film-interval.
//
// Words of the rules. The table below uses these:
//
// - The cgroup is the group of processes that Linux limits together. In a
//   container, it is the container's (src/base/machine/cgroup.h).
// - A major page fault is a wait for a page of memory to come from the disk. A
//   thread is stalled when it waits for memory, a processor or IO, the reading
//   and writing of files. The kernel keeps the time that at least one thread
//   was stalled (include/umbra/base/machine/io_wait.h).
// - A pass is one sample of every pixel. The devices, CPUs and GPUs, take the
//   passes one batch after another
//   (include/umbra/contract/pass/pass_counter.h).
// - A film is the image that a render node sends to the coordinator node, which
//   folds it into the product's image. The film interval is the time between
//   two films (include/umbra/coordinator/run/film_interval.h).
//
// The rules, by the name the report gives them:
//
//   memory-limit      the cgroup reached its memory limit, and the frame had
//                     1,000 major page faults or more
//   memory-stall      threads were stalled for memory 10% of the frame or
//                     more, with 1,000 major page faults or more, and the
//                     cgroup did not reach a memory limit
//   cpu-limit         the cgroup's CPU limit is below the CPUs that umbra may
//                     run on, and stopped umbra in 10% or more of the
//                     limit's periods
//   cpu-pressure      threads were stalled for a CPU 10% of the frame or
//                     more, while the cgroup used under 90% of the CPUs it
//                     may use, and cpu-limit does not fire
//   load-io           loading the stage was blocked on IO half its time or
//                     more. Meanwhile umbra read from the disk, or the
//                     scene's file is on a network mount or an other mount
//   write-io          the same for writing a product, with umbra writing
//   checkpoint-io     the same for writing a checkpoint
//   device-throttled  heat or a power cap slowed a device down 10% of its
//                     render time or more
//   device-share      a device rendered under 5% as many passes as the
//                     fastest device of its render node, which rendered 20 or
//                     more
//   network-buffer    a render node's devices waited 10% of their render time
//                     or more while a film of theirs was being sent, and a
//                     kernel caps the connection's buffer below the size that
//                     umbra wants
//   retransmissions   1% or more of the TCP segments sent to a render node,
//                     and 100 or more, were sent again
//   too-few-passes    the frame had fewer passes than devices to render them
//   film-interval     the films of the render nodes cost the coordinator node
//                     more than its budget, even at the longest film interval
//
// The time blocked on IO is the larger of two measures: the kernel's, and that
// of umbra's own samples (base::machine::BlockedOn). The kinds of mount are in
// include/umbra/base/machine/file_system.h. src/contract/metric/hints.cc says
// how each rule decides, and why. src/contract/metric/device_hints.cc says it
// for the two rules of one device.
//
// Who applies the rules. The coordinator node applies them all, as it makes the
// report of a frame (include/umbra/coordinator/run/frame_report.h). The render
// nodes send it their figures, and the state of their machines:
//
//   memory-limit, memory-stall,       for the coordinator node, and for each
//   cpu-limit, cpu-pressure           render node
//   load-io                           for each render node, which loads
//   write-io, checkpoint-io           for the coordinator node, which writes
//   device-throttled, device-share    for each device of each render node
//   network-buffer, retransmissions,  for each render node's connection
//   film-interval
//   too-few-passes                    for the frame
//
// The remedy. A remedy gives a value only when the value follows from what
// umbra measured. A memory limit follows from the peak RSS
// (include/umbra/contract/metric/peak_rss.h) and the limit reached. A CPU limit
// follows from the CPUs that umbra may run on. A buffer limit follows from the
// size that umbra asks for. umbra cannot measure what a disk can deliver, or
// where a link loses data. For those, the hint gives the commands that measure
// them. umbra never changes the system, and never runs the commands itself.
// Most of them need root, and change the machine for its other programs too.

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
  // The system over the frame, on the machine whose figures are read. On a
  // render node, it covers the frame from the start of its sync to its end. On
  // the coordinator node, it covers it from its announcement to its report.
  base::machine::SystemFigures system;
  // The load of the stage, which comes before the frame's span. Only the first
  // frame that a render node renders has one, so the load-io hint fires once.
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
// that fires it. A healthy machine fires none. The hints name no render node. A
// caller that reads a render node's figures puts its name in each hint.
[[nodiscard]] std::vector<Hint> HintsOf(const FrameStatistics& frame,
                                        const HintContext& context);

// A render node's connection over a frame, as the network rules read it.
struct NodeLink {
  // The render node, by its host's name.
  base::identity::HostName render_node;
  // The time the render node's devices spent rendering the frame, summed
  // over its devices.
  PhaseTime rendering{};
  // The film wait, summed over the devices: the part of `rendering` in which
  // they had no pass to render, while a film of theirs was being sent
  // (src/network/service/film_waits.h). A film still on its way holds up the
  // next one, and the product's end with it.
  PhaseTime film_wait{};
  // The bytes the coordinator node received from the render node over the
  // frame, mostly its films.
  base::quantity::Bytes received_bytes{0};
  // The TCP segments, the pieces that TCP splits data into, that the
  // coordinator node sent the render node over the frame. Then those among them
  // that were sent again. Both are 0 over a transport in memory.
  base::quantity::SegmentCount segments_sent;
  base::quantity::SegmentCount segments_retransmitted;
  // The size umbra wants for each buffer of the connection, so that the link
  // stays full (include/umbra/network/transport/tcp_transport.h).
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
  // The time its processor was slowed down by heat.
  PhaseTime thermal{};
  // The time its processor was slowed down by its power cap or a power brake
  // (include/umbra/base/machine/live_devices.h).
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
  // The devices that can render the frame, because it fits their memory, over
  // every render node.
  base::quantity::DeviceCount devices;
  // The time the frame took to render, from its first commit to its last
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
