// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra stats [--frame=<time>] [--node=<n>] [--json] [--against=<dir>]
// <dir>` shows the stats report of a run on stdout
// (docs/adr/0073-umbra-stats-shows-a-runs-report.md). `<dir>` is the run's
// directory, or one of its stats files. The command reads the files
// (apps/umbra/stats_files.h), and lays out their figures
// (apps/umbra/stats_view.h):
// - a run of one frame, or the frame of --frame, shows the frame's detail;
// - a run of several frames shows its totals, and a line per frame;
// - --node keeps one render node of the frame;
// - --json writes the reports joined into one JSON object, with the totals;
// - --against compares the run with a base run, frame by frame
//   (apps/umbra/stats_compare.h). --frame then chooses the frame of both.
//
// The command touches neither the hardware nor the libraries, and opens no
// scene. A path with no stats file, or a file of another schema, is a usage
// error. A file that cannot be read is a failure.

#pragma once

#include <array>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The options of `umbra stats`. Stats checks --frame and --node against the
// run's files.
inline constexpr std::array<cli::OptionSpec, 5> kStatsOptions = {
    cli::ValueOption('\0', "frame", "time", {},
                     "show this frame: its time code, or 'default'"),
    cli::ValueOption('\0', "node", "n", {},
                     "show the render node of this number alone"),
    cli::FlagOption('\0', "json", "write the reports and totals as JSON"),
    cli::ValueOption('\0', "against", "dir", {},
                     "compare the run with this base run"),
    kHelpOption,
};

// `umbra stats`, as the parser and the help see it.
inline constexpr cli::CommandSpec kStatsCommand = {
    .name = "stats",
    .summary = "Show the stats report of a run",
    .options = kStatsOptions,
    .arguments = "<dir>",
    .argument_choices = {},
};

// Runs `stats`, the command line of `umbra stats`. It reads the run's stats
// files and prints their figures. Returns umbra's exit status.
int Stats(const cli::ParsedCommand& stats);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
