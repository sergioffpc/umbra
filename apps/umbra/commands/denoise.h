// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra denoise` denoises the frames that a scene's runs have rendered, each
// into its own file:
//
//   umbra denoise [--devices=all,<cpu|gpu> | --devices=<name>[,<name>...]]
//                 [--render-settings=<name>] [--root=<dir>]
//                 [--frames=<start>..<end>] [--exclude-product=<name>]...
//                 [--overwrite] [--dry-run] <scene>
//
// The problem. A render leaves frames with some noise in them. Denoising them
// takes a few seconds each, and may be done again with other settings, or once
// the frames around a frame are rendered too. So the denoise is a step of its
// own, after the render, and does not render anything again
// (docs/adr/0100-umbra-denoise-denoises-the-frames-on-disk.md).
//
// The solution. The command takes the scene, the settings' name and the root as
// `umbra render` does, so it finds the run directories that the runs wrote,
// as `umbra encode` does. It denoises every frame of every product there, and
// adds the result to the frame's file as the layer umbraDenoise
// (include/umbra/denoise/denoise.h).
//
// Devices. --devices chooses the devices as `umbra render` does, with the same
// code (apps/umbra/devices.h), and of one kind. The CPU is the default: one
// denoiser on every thread. Named CPU nodes, as cpu0, keep it on their cores.
// With GPUs, one denoiser runs on each, and each takes the next frame. A
// machine without the devices asked for is a usage error, and the command
// never takes the other kind in their place. none,<kind> is a usage error
// too, since the command has no render nodes.
//
// The dry run. A render farm wants to know that a job can denoise before it
// queues it, perhaps before the frames are rendered. With --dry-run, the
// command makes every check that needs no frame. It opens the stage and its
// render settings without payloads, and checks the products and their vars,
// as the denoise does before it reads the frames: a product with a color var
// and without a var of the albedo or the normal is refused, and so is a name
// of --exclude-product that names no product. It reads no run directory and
// no frame, looks for no device of --devices, which the machine of the
// denoise holds, and writes nothing. Then it prints one line of JSON on stdout,
// as `umbra render --dry-run` does, broken here to fit:
//
//   {"version":"0.5.0","commit":"0fcdbdb02ceb9c4e1d2a7b3f8e6d5c4b3a291807",
//    "scene":"shot010","settings":"final",
//    "directory":"/mnt/renders/shot010/final"}
//
// `directory` is the settings' directory, as an absolute path. The dry run
// exits with 0 when the checks pass, and with 2 and the message of the command
// when they do not, also for a scene that cannot be read. It exits with 1 when
// the libraries fail to initialize or the line fails to serialize.
//
// Exit statuses and signals. A render farm reads the exit status to know what
// to do next:
//
//   status   when
//   0        every frame was handled
//   75       SIGTERM or SIGINT stopped the denoise
//   1        a failure midway, or a file of figures that
//            cannot be written
//   2        a usage error, found before anything is written
//
// On SIGTERM or SIGINT, the command stops (apps/umbra/stop_signals.h). During
// the plan, it stops once the plan is made, and writes nothing. During the
// denoise, each denoiser finishes the frame that it is denoising, writes it,
// and takes no other. It writes the figures of the frames it denoised, and a
// warning after the summary line says how many frames it left. Going on is
// running the same command again: it skips the frames that have the
// umbraDenoise layer, and denoises the rest. There is no checkpoint. A second
// signal changes nothing: it prints "already stopping; Ctrl-\ ends at once".
// Only Ctrl-\ (SIGQUIT) ends umbra at once (apps/umbra/thread_stacks.h). A
// frame's file is replaced only once its result is whole, so every file stays
// whole, and the frames in progress are denoised again by the next command.
//
// The steps:
//
// 1. Check the options, then initialize the libraries.
// 2. With --dry-run, read the render settings from the scene's layers, check
//    the products and their vars, and print the line. The dry run ends here.
// 3. Find the devices of --devices on this machine.
// 4. Read the render settings, check the products and their vars, and find
//    the run directories. Then plan the denoise
//    (include/umbra/denoise/denoise_plan.h), which reads the header of every
//    frame and refuses what it cannot denoise, before anything is written: a
//    product whose frames would hold the denoise of both kinds of device
//    among them.
// 5. Make the denoisers, and denoise the frames of the plan.
// 6. End with one summary line, and join the figures of each frame denoised
//    into the settings' directory's stats.denoise.json
//    (include/umbra/denoise/denoise_stats.h).

#pragma once

#include <array>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The options of `umbra denoise`.
inline constexpr std::array<cli::OptionSpec, 8> kDenoiseOptions = {
    cli::ValueOption('\0', "devices", "list", {},
                     "the devices to denoise on, of one kind: all,cpu, "
                     "all,gpu, or names, one denoiser on each GPU "
                     "(default: all,cpu)"),
    cli::ValueOption('\0', "render-settings", "name", {},
                     "the name of the RenderSettings prim the run rendered "
                     "with, final for /Render/final (default: the stage's)"),
    cli::ValueOption('\0', "root", "dir", {},
                     "the directory of the run directories, "
                     "<dir>/<scene>/<settings>/<frames> (default: "
                     "output)"),
    cli::ValueOption('\0', "frames", "start..end", {},
                     "the time codes of the frames to denoise, both "
                     "included, or one (default: every frame)"),
    cli::ValueOption('\0', "exclude-product", "productName", {},
                     "leave out the product of this productName; may be "
                     "given more than once"),
    cli::FlagOption('\0', "overwrite",
                    "denoise again the frames that have the umbraDenoise "
                    "layer (default: skip them)"),
    cli::FlagOption('\0', "dry-run",
                    "check the denoise without reading a frame, and print "
                    "its settings as one line of JSON"),
    kHelpOption,
};

// `umbra denoise`, as the parser and the help see it.
inline constexpr cli::CommandSpec kDenoiseCommand = {
    .name = "denoise",
    .summary = "Denoise the frames of a scene's runs, each into its own file",
    .options = kDenoiseOptions,
    .arguments = "<scene>",
    .argument_choices = {},
};

// Runs `denoise`, the command line of `umbra denoise`. It plans the denoise,
// denoises each frame of the plan, ends with a summary line, and writes the
// figures of the frames. With --dry-run, it checks the products and prints
// their line instead. Returns umbra's exit status: 0, 1 for a failure midway
// or a file of figures that cannot be written, 2 for a usage error found
// before anything is written, or 75 when SIGTERM or SIGINT stops the denoise.
int Denoise(const cli::ParsedCommand& denoise);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
