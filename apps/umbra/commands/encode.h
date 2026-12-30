// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra encode` makes movies of the frames that a scene's runs have rendered:
//
//   umbra encode [--render-settings=<name>] [--root=<dir>]
//                [--layer=<name>] <scene>
//
// The problem. A render of an animation leaves many image files. The tasks of a
// render farm leave them in several run directories, such as `1-24/` and
// `25-48/`. People want to watch one movie.
//
// The solution. The command takes the scene, the settings' name and the root as
// `umbra render` does, so it finds the directories that the runs wrote
// (include/umbra/coordinator/directory/run_directory.h). For each render
// product, it joins the frames of every run into one movie,
// `<scene>-<product>.mp4`. The movie goes in the settings' directory, beside
// the run directories. include/umbra/movie/movie_plan.h owns the movie's name,
// and include/umbra/movie/encode.h explains the movie, which is HDR10 AV1.
//
// A movie to review. Frames that are not finished have images too, with noise,
// after a render with --to-pass or a suspended one
// (apps/umbra/commands/render.h). They make a movie as finished ones do. The
// command warns how many they are, and puts the time in the movie's name, so it
// never takes the name of the final movie.
//
// An encode takes long, so the command checks everything first:
//
// 1. Check the options, then initialize the libraries.
// 2. Read the render settings from the scene's layers. Then check that:
//    a. every product has its frames, each in one run directory only, and every
//       frame that the name of a run directory gives has its image;
//    b. no movie's file exists.
// 3. Encode each movie in two passes. A summary line ends each movie.
// 4. Write the figures of the movies into `stats.encode.json`, in the
//    settings' directory (include/umbra/movie/encode_stats.h). The file holds
//    the movies of this command alone. When a movie fails, the file holds
//    those before it, and the command ends with the movie's error. A command
//    refused in steps 1 and 2 leaves the file as it was.

#pragma once

#include <array>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The options of `umbra encode`. ParseEncode checks --root, and
// movie::ReadSequence checks --layer.
inline constexpr std::array<cli::OptionSpec, 4> kEncodeOptions = {
    cli::ValueOption('\0', "render-settings", "name", {},
                     "the name of the RenderSettings prim the run rendered "
                     "with, final for /Render/final (default: the stage's)"),
    cli::ValueOption('\0', "root", "dir", {},
                     "the directory of the run directories, "
                     "<dir>/<scene>/<settings>/<frames> (default: "
                     "output)"),
    cli::ValueOption('\0', "layer", "name", {},
                     "the layer the movies show (default: the "
                     "denoised var, or the color var without "
                     "one)"),
    kHelpOption,
};

// `umbra encode`, as the parser and the help see it.
inline constexpr cli::CommandSpec kEncodeCommand = {
    .name = "encode",
    .summary = "Encode the frames of a run into HDR10 AV1 movies",
    .options = kEncodeOptions,
    .arguments = "<scene>",
    .argument_choices = {},
};

// Runs `encode`, the command line of `umbra encode`. It plans the movies,
// encodes each and ends it with a summary line, then writes their figures.
// Returns umbra's exit status.
int Encode(const cli::ParsedCommand& encode);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
