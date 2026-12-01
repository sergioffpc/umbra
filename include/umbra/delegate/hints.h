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
// that show the problem (include/umbra/delegate/frame_statistics.h); what
// explains it, the state of the system they point at, read from the system
// itself (include/umbra/core/system_figures.h, and for a distributed
// render the link of each worker's connections,
// include/umbra/device/worker_figures.h); and the remedy, the setting to
// change, as a command the user can run.
//
// A rule fires only when a figure of the run and a figure of the system
// agree on the cause: a slow commit alone is no hint, a slow commit whose
// connection's buffer the kernel capped is. Where a rule needs a threshold,
// it is a constant of umbra's, chosen to stay quiet on a healthy machine:
// no phase shorter than a second fires one, since its time is too short to
// be worth a change of the system. The rules, by the name the report gives
// them:
//
//   memory-limit     1,000 major page faults or more in the frame, while
//                    the cgroup reached its memory limit
//   cpu-limit        the cgroup's CPU limit, below the CPUs umbra may run
//                    on, throttled it 10% of the frame or more
//   load-io          loading the stage blocked on IO half its time or more,
//                    while umbra read from the disk or a network mount
//   write-io         writing a product blocked on IO half its time or more,
//                    while umbra wrote to the disk or a network mount
//   network-buffer   a worker's connections took half of the commit or of
//                    a product's render or more, while this machine's
//                    kernel caps the data connection's buffer below the
//                    size umbra wants for it
//   retransmissions  1% or more of the TCP segments sent to a worker in a
//                    phase, and 100 or more, were sent again
//
// A remedy gives a value only when the value follows from what umbra
// measured: a memory limit from the peak RSS and the limit reached, a CPU
// limit from the CPUs umbra runs on, a buffer limit from the size umbra
// asks for. When the value depends on what umbra cannot measure, the
// throughput of a disk, the errors of a link, the hint gives the commands
// that measure it. umbra never changes the system, and never runs the
// commands it suggests: most need root, and change the machine for every
// other process on it.

#ifndef UMBRA_DELEGATE_HINTS_H_
#define UMBRA_DELEGATE_HINTS_H_

#include <optional>
#include <string>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/core/system_figures.h"
#include "umbra/delegate/frame_statistics.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate {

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
  // The worker it is about, by its host's name; empty for one about this
  // machine.
  std::string worker;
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

// The hints `frame`'s figures fire, with those of `context`, in the order
// of the rules in the file's description, then of the products and the
// workers; none on a healthy machine.
[[nodiscard]] std::vector<Hint> HintsOf(const FrameStatistics& frame,
                                        const HintContext& context);

// Whether `hint` is the same finding as `other`, about the same thing,
// though its figures may differ: the run writes each finding once.
[[nodiscard]] bool IsSameFinding(const Hint& hint, const Hint& other);

// The info line of `hint`: "hint: " and its finding, then its remedy, each
// of the remedy's lines indented under it.
[[nodiscard]] std::string HintLine(const Hint& hint);

}  // namespace umbra::delegate

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_HINTS_H_
