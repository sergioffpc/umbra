// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra stats` shows on stdout the figures that a scene's runs have written
// (docs/adr/0081-umbra-stats-takes-the-scene.md):
//
//   umbra stats [--render-settings=<name>] [--root=<dir>]
//               [--frame=<time>] [--node=<n>] [--json]
//               [--compare=<scene>] [--compare-render-settings=<name>]
//               [--compare-root=<dir>] <scene>
//
// The problem. Each frame of a run leaves a stats file, one long line of JSON.
// A person who asks why a render is slow cannot read many of them.
//
// The solution. The command finds the runs as `umbra encode` does, in the
// settings' directory `<root>/<scene>/<settings>/`
// (include/umbra/coordinator/directory/run_directory.h). It joins the stats
// files of every run there (apps/umbra/stats_files.h), so the tasks of a render
// farm (`1-24/`, `25-48/`) show as one run. Then it lays out their figures
// (apps/umbra/stats_view.h):
//
// - one frame joined, or the frame of --frame, shows in detail;
// - several frames show their totals, and the runs not completed;
// - --node keeps one render node of the frame;
// - --json writes the files joined into one JSON object, with the totals.
//
// After the frames come the figures of the commands that follow a render, from
// files in the settings' directory: the denoise that `umbra denoise` made of
// the frames, from `stats.denoise.json` (apps/umbra/stats_denoise.h), and the
// movies that `umbra encode` made of them, from `stats.encode.json`
// (apps/umbra/stats_movies.h). With --node or a base, neither shows. With
// --frame, the denoise shows that frame's entries, and the movies do not
// show.
//
// The base. To tell whether a change made a render faster, one compares it with
// a render from before. --compare, --compare-render-settings and --compare-root
// give the scene, the settings and the root of those runs, the base. Each is by
// default that of the runs themselves. The command then compares the two, frame
// by frame (apps/umbra/stats_compare.h), and --frame chooses the frame of both.
//
// 1. Check the options.
// 2. Find the settings' name: --render-settings, or else the stage's render
//    settings, read from the scene's layers without their payloads. A scene
//    that cannot be read, such as a directory or a stats file, is a failure.
// 3. List the run directories, and join their stats files. No run, and a frame
//    that two run directories hold, are usage errors.
// 4. With a base, find its runs and join them alike. A base that is the runs
//    themselves is a usage error.
// 5. Without a base or --node, read `stats.denoise.json` when it is there, and
//    without --frame too, `stats.encode.json`. A file that umbra did not write
//    is a usage error.
// 6. Print the frames, the denoise and the movies, or the comparison with the
//    base.
//
// The command touches no hardware, and reads no more of the scene than its
// render settings.

#pragma once

#include <array>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The options of `umbra stats`. Stats checks --frame and --node against the
// runs' files.
inline constexpr std::array<cli::OptionSpec, 9> kStatsOptions = {
    cli::ValueOption('\0', "render-settings", "name", {},
                     "the name of the RenderSettings prim the runs rendered "
                     "with, final for /Render/final (default: the stage's)"),
    cli::ValueOption('\0', "root", "dir", {},
                     "the directory of the run directories, "
                     "<dir>/<scene>/<settings>/<frames> (default: output)"),
    cli::ValueOption('\0', "frame", "time", {},
                     "show this frame: its time code, or 'default'"),
    cli::ValueOption('\0', "node", "n", {},
                     "show the render node of this number alone"),
    cli::FlagOption('\0', "json", "write the reports and totals as JSON"),
    cli::ValueOption('\0', "compare", "scene", {},
                     "compare with the runs of this scene (default: the "
                     "scene)"),
    cli::ValueOption('\0', "compare-render-settings", "name", {},
                     "compare with the runs of these render settings "
                     "(default: --render-settings's)"),
    cli::ValueOption('\0', "compare-root", "dir", {},
                     "compare with the runs under this root (default: "
                     "--root's)"),
    kHelpOption,
};

// `umbra stats`, as the parser and the help see it.
inline constexpr cli::CommandSpec kStatsCommand = {
    .name = "stats",
    .summary = "Show the stats report of a scene's runs",
    .options = kStatsOptions,
    .arguments = "<scene>",
    .argument_choices = {},
};

// Runs `stats`, the command line of `umbra stats`. It joins the stats files
// of the scene's runs and prints their figures. Returns umbra's exit
// status.
int Stats(const cli::ParsedCommand& stats);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
