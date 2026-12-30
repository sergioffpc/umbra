// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra denoise` denoises the frames that a scene's runs have rendered, each
// into its own file:
//
//   umbra denoise [--devices=all,<cpu|gpu> | --devices=<name>[,<name>...]]
//                 [--render-settings=<name>] [--root=<dir>]
//                 [--frames=<start>..<end>] [--exclude-product=<name>]...
//                 [--overwrite] <scene>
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
// 1. Check the options, then initialize the libraries.
// 2. Find the devices of --devices on this machine.
// 3. Read the render settings from the scene's layers, and find the run
//    directories. Then plan the denoise (include/umbra/denoise/denoise_plan.h),
//    which reads the header of every frame and refuses what it cannot denoise,
//    before anything is written: a product whose frames would hold the
//    denoise of both kinds of device among them.
// 4. Make the denoisers, and denoise the frames of the plan.
// 5. End with one summary line, and join the figures of each frame into the
//    settings' directory's stats.denoise.json
//    (include/umbra/denoise/denoise_stats.h).

#pragma once

#include <array>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The options of `umbra denoise`.
inline constexpr std::array<cli::OptionSpec, 7> kDenoiseOptions = {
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
// figures of the frames. Returns umbra's exit status: 0, 1 for a failure
// midway or a file of figures that cannot be written, or 2 for a usage error
// found before anything is written.
int Denoise(const cli::ParsedCommand& denoise);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
