// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra encode [--render-settings=<name>] [--root=<dir>] [--layer=<name>]
// <scene>` encodes the frames of a scene's runs into one movie per render
// product. The command reads the scene's render settings. It finds each
// product's frames in every completed run directory of that scene and those
// settings (include/umbra/coordinator/directory/run_directory.h). The `1-24/`
// and `25-48/` of two render farm tasks count alike. Each movie is HDR10 AV1,
// named
// `<product>.mp4`. It goes in the settings' directory, beside the run
// directories (apps/umbra/movies.h, include/umbra/movie/encode.h).
//
// 1. Check the options, then initialize the libraries.
// 2. Read the render settings from the scene's layers. Before it encodes
//    anything, the command checks that:
//    a. no run directory holds a checkpoint;
//    b. every product has each of its frames, in exactly one run directory;
//    c. no movie's file exists.
// 3. Encode each movie in two passes. A summary line ends each movie.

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
// then encodes each and ends it with a summary line. Returns umbra's exit
// status.
int Encode(const cli::ParsedCommand& encode);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
