// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra check` says whether a scene's frame fits each device of the machine,
// and what takes the memory
// (docs/adr/0101-the-memory-a-scene-takes-is-checked-by-a-command-of-its-own-which-syncs-the-frame.md):
//
//   umbra check [--render-settings=<name>] [--devices=<list>]
//               [--frames=<start..end>] [--json] <scene>
//
// The problem. A frame that does not fit a GPU is found only once the run has
// loaded the scene, minutes into the run or hours into a farm's queue, and the
// error does not say what took the memory.
//
// The solution. The command loads the whole stage, and syncs the frame through
// Hydra as a render node does, dicing included
// (include/umbra/render/frontend/session/session.h, Session::EstimateFrame).
// Each device then estimates what it would hold, and commits nothing
// (include/umbra/device/pipeline/memory_estimate.h). The estimate becomes a
// tree of the stage's prims (include/umbra/device/pipeline/memory_tree.h), and
// each device a verdict: it fits, it does not fit, or it cannot tell
// (include/umbra/device/pipeline/memory_check.h, which shows the text).
//
// What it checks:
// - the devices: every device of the machine, the CPU nodes and the usable
//   GPUs, both kinds at once. --devices takes the value of `umbra render`,
//   which names devices of one kind;
// - the frames: the first of the stage's time codes, or the default time when
//   the stage authors none. --frames takes the value of `umbra render`, and
//   checks each frame of the range, one whole sync each. Each node of a tree
//   then holds its largest range over the frames, and names its frame.
//
// The output. The text goes to stdout: the line of each group of devices with
// the same kind, capacity and estimate, the tree of each group that may not
// fit, and the hints of the check
// (include/umbra/render/frontend/session/memory_hints.h). With --json, the same
// figures go to stdout as one line of JSON instead, for scripts. The progress
// and the diagnostics go to stderr. The command writes no file and no run
// directory. penumbra does not run it: a user runs it before submitting a job.
//
// Exit statuses:
//
//   status   when
//   0        a device fits every frame checked
//   1        no device fits, or none can tell; or a failure
//   2        a usage error

#pragma once

#include <array>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The options of `umbra check`. ParseDevices and ParseFrames check the
// values of --devices and --frames.
inline constexpr std::array<cli::OptionSpec, 5> kCheckOptions = {
    cli::ValueOption('\0', "render-settings", "name", {},
                     "the name of the RenderSettings prim to check with, "
                     "final for /Render/final (default: the stage's)"),
    cli::ValueOption('\0', "devices", "list", {},
                     "the devices to check, of one kind: all,cpu, all,gpu "
                     "or names (default: every device of the machine)"),
    cli::ValueOption('\0', "frames", "start..end", {},
                     "the time codes to check, both included, or one "
                     "(default: the stage's first)"),
    cli::FlagOption('\0', "json",
                    "print the verdicts, the trees and the hints as one line "
                    "of JSON"),
    kHelpOption,
};

// `umbra check`, as the parser and the help see it.
inline constexpr cli::CommandSpec kCheckCommand = {
    .name = "check",
    .summary = "Check whether a scene's frame fits each device",
    .options = kCheckOptions,
    .arguments = "<scene>",
    .argument_choices = {},
};

// Runs `check`, the command line of `umbra check`. Returns umbra's exit
// status: 0 when a device fits every frame checked, 1 when none does or on a
// failure, and 2 on a usage error.
int Check(const cli::ParsedCommand& check);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
